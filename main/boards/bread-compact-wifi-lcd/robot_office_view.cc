#include "robot_panel.h"

#include <algorithm>
#include <string_view>

namespace {
using View = std::string_view;

struct Badge {
    uint32_t color;
    const char* chinese;
    const char* english;
};

Badge Describe(View state) {
    if (state == "approved")
        return {0x19bd7e, "已连接 · 已批准", "Online"};
    if (state == "retrying")
        return {0xffb829, "正在重试", "Retrying"};
    if (state == "connecting")
        return {0xffb829, "连接中", "Connecting"};
    if (state == "pending")
        return {0xffb829, "等待批准", "Pending"};
    if (state == "querying")
        return {0x348aff, "查询中", "Querying"};
    if (state == "revoked")
        return {0xff5656, "授权已撤销", "Revoked"};
    if (state == "error")
        return {0xff5656, "查询失败", "Query failed"};
    if (state == "usb")
        return {0x96aabc, "仅 USB Bridge", "USB only"};
    return {0xff5656, "连接异常", "Offline"};
}

bool IsDate(View value) {
    if (value.size() < 10)
        return false;
    for (int i = 0; i < 10; ++i) {
        if (i == 4 || i == 7) {
            if (value[i] != '-')
                return false;
        } else if (value[i] < '0' || value[i] > '9') {
            return false;
        }
    }
    return true;
}

}  // namespace

void RobotPanel::DrawBriefcase(lv_layer_t* layer) {
    lv_area_t bounds;
    lv_obj_get_coords(briefcase_, &bounds);
    const auto bg = palette().bg;
    auto rect = [&](int x, int y, int w, int h, int radius, uint32_t color) {
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        d.radius = radius;
        d.bg_color = lv_color_hex(color);
        lv_area_t a{bounds.x1 + x, bounds.y1 + y, bounds.x1 + x + w - 1, bounds.y1 + y + h - 1};
        lv_draw_rect(layer, &d, &a);
    };
    rect(15, 9, 12, 9, 3, office_color_);
    rect(18, 12, 6, 4, 1, bg);
    rect(8, 14, 26, 19, 3, office_color_);
    rect(8, 21, 26, 2, 0, bg);
    rect(17, 19, 8, 7, 1, bg);
    rect(19, 20, 4, 4, 1, office_color_);
}

void RobotPanel::UpdateOffice(const office_inventory::Status& status) {
    if (!briefcase_)
        return;
    const auto& prev = office_status_;
    if (status.enabled == prev.enabled && status.state == prev.state &&
        status.detail == prev.detail && status.device == prev.device &&
        status.last_error == prev.last_error && status.last_was_check == prev.last_was_check)
        return;
    office_status_ = status;
    const bool busy = status.enabled && status.state == "querying";
    if (querying_ != busy) {
        querying_ = busy;
        ShowPage();
    }
    lv_obj_set_flag(briefcase_, LV_OBJ_FLAG_HIDDEN, !status.enabled);
    if (!status.enabled || status.state == "revoked") {
        if (inventory_)
            Message("");
        if (!status.enabled) {
            ShowOfficeDetails(false);
            return;
        }
    }
    office_color_ = Describe(status.state).color;
    lv_obj_invalidate(briefcase_);
    if (detail_open_)
        ShowOfficeDetails(true);
}

void RobotPanel::ShowOfficeDetails(bool open) {
    if (!details_ || (!open && !detail_open_))
        return;
    detail_open_ = open;
    lv_obj_set_flag(details_, LV_OBJ_FLAG_HIDDEN, !open);
    if (!open)
        return;
    detail_time_ = lv_tick_get();
    lv_obj_scroll_to_y(details_, 0, LV_ANIM_OFF);
    const auto& status = office_status_;
    auto badge = Describe(status.state);
    auto* title = lv_obj_get_child(details_, 0);
    lv_label_set_text(title, chinese_labels_ ? badge.chinese : badge.english);
    lv_obj_set_style_text_color(title, lv_color_hex(badge.color), 0);
    std::string text;
    if (!status.device.empty())
        text = (chinese_labels_ ? "设备编号  " : "ID  ") + status.device + "\n";
    if (status.state == "approved" && !status.last_error.empty()) {
        if (status.last_was_check)
            text += chinese_labels_ ? "上次连接检查失败\n" : "Last check failed\n";
        else
            text += chinese_labels_ ? "上次查询失败\n" : "Last error\n";
        text += status.last_error;
    } else if (!status.detail.empty()) {
        text += status.detail;
    } else if (status.state == "approved") {
        text += chinese_labels_ ? "可以直接说出型号查库存。" : "Ask for stock by model.";
    } else if (status.state == "usb") {
        text += chinese_labels_ ? "请连接电脑使用 USB 录音查询。" : "Connect to Bridge by USB.";
    } else {
        text += "EnterpriseAI Server";
    }
    lv_label_set_text(lv_obj_get_child(details_, 1), text.c_str());
}

void RobotPanel::Inventory(const char* answer, bool candidates) {
    if (!heading_ || !answer || !*answer)
        return Message(answer);
    ShowOfficeDetails(false);
    stock_.clear();
    snapshot_.clear();
    inventory_ = true;
    inventory_time_ = lv_tick_get();
    View body(answer);
    constexpr View start = "在 ";
    const auto list = body.find("\n\n1. ");
    if (list != View::npos && body.starts_with(start) && IsDate(body.substr(start.size())) &&
        body.substr(0, list).find("请回复编号") != View::npos) {
        snapshot_ = body.substr(start.size(), 10);
        body.remove_prefix(list + 2);
        candidates = true;
    }
    candidates_ = candidates;
    std::string model;
    if (!candidates && ParseStock(body, model))
        SetText(model.c_str(), 9000);
    else
        SetText(body.data(), 9000);
}

// The office-query draft returns only a human-readable answer. Accept the two
// known views and fall back to the original text for unfamiliar or incomplete rows.
bool RobotPanel::ParseStock(View answer, std::string& model) {
    constexpr View qty_title = " · 系统可用库存";
    constexpr View location_title = " · 仓库找货";
    constexpr View timestamp = "快照时间 ";
    constexpr View onhand = "：现存 ";
    constexpr View available = "，系统可用 ";
    constexpr View period = "。";
    const auto newline = answer.find('\n');
    if (newline == View::npos)
        return false;
    auto header = answer.substr(0, newline);
    available_ = header.ends_with(qty_title);
    if (!available_ && !header.ends_with(location_title))
        return false;
    header.remove_suffix(available_ ? qty_title.size() : location_title.size());
    if (header.empty())
        return false;
    model = header;
    answer.remove_prefix(newline + 1);
    std::vector<StockRow> rows;
    bool warehouse = false;
    auto number = [](View v) {
        if (v.starts_with('-'))
            v.remove_prefix(1);
        return !v.empty() && v.size() <= 10 && v.find_first_not_of("0123456789") == View::npos;
    };
    while (!answer.empty()) {
        const auto next = answer.find('\n');
        const auto row = answer.substr(0, next);
        answer = next == View::npos ? View{} : answer.substr(next + 1);
        if (row.empty())
            continue;
        if (row.starts_with("来源：")) {
            const auto stamp = row.find(timestamp);
            if (stamp == View::npos || !IsDate(row.substr(stamp + timestamp.size())))
                return false;
            snapshot_ = row.substr(stamp + timestamp.size(), 10);
            if (row.find("模拟") != View::npos)
                model.insert(0, chinese_labels_ ? "模拟 " : "Demo ");
            else if (row.find("GERP") == View::npos)
                return false;
            continue;
        }
        if (row.starts_with("系统可用合计 "))
            continue;
        if (row.starts_with("仅显示部分明细")) {
            model.insert(0, chinese_labels_ ? "部分 " : "Part ");
            continue;
        }
        if (!row.starts_with("- ")) {
            // Don't silently mix production lines, unknown locations or other
            // stock types into a table labelled warehouse locations.
            warehouse = row.find("仓库垛位：") != View::npos;
            if (!warehouse)
                return false;
            continue;
        }
        const auto unit = row.find("（");
        const auto split = row.find(onhand);
        const auto avail = row.find(available);
        if (!warehouse || unit == View::npos || unit <= 2 || split == View::npos || unit >= split ||
            avail == View::npos || avail <= split + onhand.size() || !row.ends_with(period))
            return false;
        auto locator = row.substr(2, unit - 2);
        auto actual = row.substr(split + onhand.size(), avail - split - onhand.size());
        auto usable = row.substr(avail + available.size());
        usable = usable.substr(0, usable.size() - period.size());
        const auto more = usable.find("，");
        const auto suffix = more == View::npos ? View{} : usable.substr(more);
        usable = usable.substr(0, more);
        if (!number(actual) || !number(usable) ||
            (!suffix.empty() && !suffix.starts_with("，可装箱 ") && suffix != "，待判定"))
            return false;
        rows.push_back({std::string(locator), std::string(available_ ? usable : actual)});
    }
    if (rows.empty() || snapshot_.empty())
        return false;
    stock_ = std::move(rows);
    return true;
}

void RobotPanel::ShowStockRows() {
    const auto accent = lv_color_hex(state_.night ? 0x75ee9b : 0x006d65);
    const auto text = lv_color_hex(palette().text);
    const auto shade = lv_color_hex(state_.night ? 0x092517 : 0xe1efea);
    const int line = lv_font_get_line_height(font_);
    const int first = page_ * rows_;
    const int count = std::min(rows_, int(stock_.size()) - first);
    const char* quantity =
        available_ ? (chinese_labels_ ? "可用" : "Avail") : (chinese_labels_ ? "现存" : "Qty");
    const int number_width = stock_.size() < 10 ? 22 : 34;
    int quantity_width = 48;
    for (int i = first; i < first + count; ++i) {
        lv_point_t size{};
        lv_text_get_size(&size, stock_[i].quantity.c_str(), font_, 0, 0, LV_COORD_MAX,
                         LV_TEXT_FLAG_NONE);
        quantity_width = std::max(quantity_width, int(size.x) + 4);
    }
    for (int i = 0; i <= count; ++i) {
        if (!numbers_[i]) {
            numbers_[i] = lv_label_create(subtitle_);
            amounts_[i] = lv_label_create(subtitle_);
            for (auto* cell : {numbers_[i], amounts_[i]}) {
                lv_obj_remove_flag(cell, LV_OBJ_FLAG_CLICKABLE);
                lv_label_set_long_mode(cell, LV_LABEL_LONG_CLIP);
            }
            lv_obj_set_style_text_align(amounts_[i], LV_TEXT_ALIGN_RIGHT, 0);
        }
        const auto cell = [&](lv_obj_t* label, const char* value, int x, int w, lv_color_t color) {
            lv_obj_set_size(label, w, line);
            lv_obj_set_style_text_color(label, color, 0);
            lv_obj_set_style_bg_color(label, shade, 0);
            lv_obj_set_style_bg_opa(label, i % 2 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
            lv_label_set_text(label, value);
            lv_obj_align(label, LV_ALIGN_TOP_LEFT, x, 32 + i * line);
            lv_obj_remove_flag(label, LV_OBJ_FLAG_HIDDEN);
        };
        const auto* row = i ? &stock_[first + i - 1] : nullptr;
        const auto index = i ? std::to_string(first + i) + "." : "#";
        cell(numbers_[i], index.c_str(), 8, number_width, accent);
        lv_obj_set_style_text_align(captions_[i], LV_TEXT_ALIGN_LEFT, 0);
        lv_label_set_long_mode(captions_[i], LV_LABEL_LONG_SCROLL_CIRCULAR);
        cell(captions_[i], row ? row->locator.c_str() : (chinese_labels_ ? "垛位" : "Location"),
             8 + number_width, width_ - 16 - quantity_width - number_width, i ? text : accent);
        cell(amounts_[i], row ? row->quantity.c_str() : quantity, width_ - 8 - quantity_width,
             quantity_width, accent);
    }
}

void RobotPanel::ShowInventoryPage() {
    lv_obj_set_flag(subtitle_, LV_OBJ_FLAG_HIDDEN, !pages());
    if (!pages())
        return;
    const int h = height_ - kHeader;
    lv_obj_set_size(subtitle_, width_, h);
    lv_obj_set_pos(subtitle_, 0, kHeader);
    const auto accent = lv_color_hex(state_.night ? 0x75ee9b : 0x006d65);
    const auto text = lv_color_hex(palette().text);
    const char* name = candidates_ ? (chinese_labels_ ? "选择型号" : "Models")
                                   : (chinese_labels_ ? "库存明细" : "Stock");
    lv_label_set_long_mode(heading_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_text(heading_, stock_.empty() ? name : text_.c_str());
    lv_obj_set_style_text_color(heading_, accent, 0);
    lv_obj_align(heading_, LV_ALIGN_TOP_LEFT, 10, 2);
    std::string position = snapshot_;
    if (width_ <= 240 && position.size() == 10 && (!stock_.empty() || pages() > 1))
        position = position.substr(5);
    if (pages() > 1)
        position += "   " + std::to_string(page()) + "/" + std::to_string(pages());
    lv_label_set_text(position_, position.c_str());
    lv_obj_set_style_text_color(position_, text, 0);
    lv_obj_align(position_, LV_ALIGN_TOP_RIGHT, -10, 2);
    lv_point_t size{};
    lv_text_get_size(&size, position.c_str(), font_, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_obj_set_width(heading_, std::max(48, width_ - 28 - int(size.x)));
    if (!stock_.empty())
        ShowStockRows();
    const int line_height = lv_font_get_line_height(font_);
    const int first = page_ * rows_;
    for (int i = 0; i < rows_ && first + i < int(starts_.size()); ++i) {
        const int line = first + i;
        const size_t start = starts_[line];
        size_t end = line + 1 < int(starts_.size()) ? starts_[line + 1] : text_.size();
        while (end > start &&
               (text_[end - 1] == '\r' || text_[end - 1] == '\n' || text_[end - 1] == ' '))
            --end;
        auto* label = captions_[i];
        lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
        lv_obj_set_size(label, width_ - 16, line_height);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_color(label, candidates_ || line == 0 ? accent : text, 0);
        lv_obj_set_style_bg_color(label, lv_color_hex(state_.night ? 0x092517 : 0xe1efea), 0);
        lv_obj_set_style_bg_opa(label, i % 2 == 0 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_label_set_text(label, text_.substr(start, end - start).c_str());
        lv_obj_align(label, LV_ALIGN_TOP_LEFT, 8, 32 + i * line_height);
        lv_obj_remove_flag(label, LV_OBJ_FLAG_HIDDEN);
    }
    if (pages() > 1) {
        const int bar = std::max(4, (width_ - 16) / pages());
        lv_obj_set_size(meter_, bar, 3);
        lv_obj_set_pos(meter_, 8 + (width_ - 16 - bar) * page_ / (pages() - 1), h - 5);
    }
    page_time_ = lv_tick_get();
}
