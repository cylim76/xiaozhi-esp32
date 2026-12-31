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
    reset_list_ = true;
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

namespace {
void Cell(lv_obj_t*& label, lv_obj_t* parent, const char* value, int x, int y, int width,
          int height, lv_color_t color, bool striped, bool night) {
    if (!label) {
        label = lv_label_create(parent);
        lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_text_line_space(label, 0, 0);
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    }
    lv_obj_set_size(label, width, height);
    lv_obj_set_style_text_color(label, color, 0);
    lv_obj_set_style_bg_color(label, lv_color_hex(night ? 0x092517 : 0xe1efea), 0);
    lv_obj_set_style_bg_opa(label, striped ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_label_set_text(label, value);
    lv_obj_align(label, LV_ALIGN_TOP_LEFT, x, y);
    lv_obj_remove_flag(label, LV_OBJ_FLAG_HIDDEN);
}
}  // namespace

void RobotPanel::SetStockRow(InventoryLabels& cells, lv_obj_t* parent, int index) {
    const auto accent = lv_color_hex(state_.night ? 0x75ee9b : 0x006d65);
    const auto* row = index >= 0 ? &stock_[index] : nullptr;
    const int y = row ? row->top : 0;
    const int h = row ? row->height : lv_font_get_line_height(font_);
    const bool stripe = row && index % 2 == 0;
    const auto number = row ? std::to_string(index + 1) + "." : "#";
    const char* qty =
        available_ ? (chinese_labels_ ? "可用" : "Avail") : (chinese_labels_ ? "现存" : "Qty");
    Cell(cells.number, parent, number.c_str(), 8, y, number_width_, h, accent, stripe,
         state_.night);
    Cell(cells.value, parent, row ? row->locator.c_str() : (chinese_labels_ ? "垛位" : "Location"),
         8 + number_width_, y, width_ - 16 - number_width_ - amount_width_, h,
         row ? lv_color_hex(palette().text) : accent, stripe, state_.night);
    Cell(cells.quantity, parent, row ? row->quantity.c_str() : qty, width_ - 8 - amount_width_, y,
         amount_width_, h, accent, stripe, state_.night);
    lv_obj_set_style_text_align(cells.quantity, LV_TEXT_ALIGN_RIGHT, 0);
}

void RobotPanel::LayoutInventory() {
    // Native vertical scrolling clips the body below both headers. Never reset
    // the reading position on a clock, speech, brightness or theme update.
    const int offset = reset_list_ ? 0 : lv_obj_get_scroll_y(list_);
    reset_list_ = false;
    list_height_ = 0;
    const auto accent = lv_color_hex(state_.night ? 0x75ee9b : 0x006d65);
    const auto text = lv_color_hex(palette().text);
    const int h = height_ - kHeader;
    const int line = lv_font_get_line_height(font_);
    lv_obj_remove_flag(subtitle_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(subtitle_, width_, h);
    lv_obj_set_pos(subtitle_, 0, kHeader);
    lv_obj_set_style_bg_color(list_, accent, LV_PART_SCROLLBAR);
    const auto measure = [&](const char* s, int width = LV_COORD_MAX) {
        lv_point_t size{};
        lv_text_get_size(&size, s, font_, 0, 0, width, LV_TEXT_FLAG_NONE);
        return size;
    };
    const auto date = !stock_.empty() && width_ <= 240 && snapshot_.size() == 10
                          ? snapshot_.substr(5)
                          : snapshot_;
    lv_label_set_text(position_, date.c_str());
    lv_obj_set_style_text_color(position_, text, 0);
    lv_obj_align(position_, LV_ALIGN_TOP_RIGHT, -10, 2);
    const int heading_width = std::max(48, width_ - 28 - int(measure(date.c_str()).x));
    const auto name = candidates_ ? (chinese_labels_ ? "选择型号" : "Models")
                                  : (chinese_labels_ ? "库存明细" : "Stock");
    const char* title = stock_.empty() ? name : text_.c_str();
    const auto title_size = measure(title, heading_width);
    // Very long identifiers belong in the scrollable area too. Keep a compact
    // pinned title instead of letting the model consume the whole display.
    const bool long_title = !stock_.empty() && title_size.y > std::min(line * 2, h - 3 * line - 4);
    const int title_height = long_title ? line : std::max(line, int(title_size.y));
    lv_label_set_long_mode(heading_, long_title ? LV_LABEL_LONG_DOT : LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(heading_, 0, 0);
    lv_obj_set_size(heading_, heading_width, title_height);
    lv_label_set_text(heading_, title);
    lv_obj_set_style_text_color(heading_, accent, 0);
    lv_obj_align(heading_, LV_ALIGN_TOP_LEFT, 10, 2);
    int top = title_height + 3;
    int length = 0;
    lv_obj_set_flag(full_model_, LV_OBJ_FLAG_HIDDEN, !long_title);
    if (long_title) {
        length = measure(title, width_ - 16).y;
        Cell(full_model_, list_body_, title, 8, 0, width_ - 16, length, accent, false,
             state_.night);
    }
    if (stock_.empty()) {
        length = int(starts_.size()) * line;
    } else {
        number_width_ =
            std::max(22, int(measure((std::to_string(stock_.size()) + ".").c_str()).x) + 4);
        amount_width_ = 48;
        for (const auto& row : stock_)
            amount_width_ = std::max(amount_width_, int(measure(row.quantity.c_str()).x) + 4);
        const int locator_width = width_ - 16 - number_width_ - amount_width_;
        for (auto& row : stock_) {
            row.top = length;
            row.height = std::max(line, int(measure(row.locator.c_str(), locator_width).y));
            length += row.height;
        }
        lv_obj_set_size(columns_, width_, line);
        lv_obj_set_pos(columns_, 0, top);
        SetStockRow(column_labels_, columns_, -1);
        top += line;
    }
    const int viewport = std::max(1, h - top - 3);
    lv_obj_set_size(list_, width_, viewport);
    lv_obj_set_pos(list_, 0, top);
    lv_obj_set_size(list_body_, width_, length);
    lv_obj_update_layout(list_);
    lv_obj_scroll_to_y(list_, std::clamp(offset, 0, std::max(0, length - viewport)), LV_ANIM_OFF);
    first_row_ = -1;
    list_height_ = viewport;
    DrawInventoryRows();
}

void RobotPanel::DrawInventoryRows() {
    if (!inventory_ || !list_height_)
        return;
    // A last touch sample can overrun the bottom by a few pixels even with
    // elasticity disabled. Bound it before release, so there is no bounce.
    const int limit = std::max(0, int(lv_obj_get_height(list_body_)) - list_height_);
    const int current = lv_obj_get_scroll_y(list_);
    const int offset = std::clamp(current, 0, limit);
    if (offset != current)
        lv_obj_scroll_to_y(list_, offset, LV_ANIM_OFF);
    const int line = lv_font_get_line_height(font_);
    const int total = stock_.empty() ? starts_.size() : stock_.size();
    int first = offset / line;
    if (!stock_.empty()) {
        first = 0;
        while (first < total && stock_[first].top + stock_[first].height <= offset)
            ++first;
    }
    if (first_row_ == first)
        return;
    first_row_ = first;
    // Reuse only the visible rows plus one partial row. LVGL scrolls their
    // parent in pixels between row changes, with no snap or release animation.
    const int count = std::min(total - first, (list_height_ + line - 1) / line + 1);
    if (int(list_rows_.size()) < count)
        list_rows_.resize(count);
    const auto accent = lv_color_hex(state_.night ? 0x75ee9b : 0x006d65);
    for (int i = 0; i < int(list_rows_.size()); ++i) {
        auto& cells = list_rows_[i];
        for (auto* obj : {cells.number, cells.value, cells.quantity})
            if (obj && (i >= count || (stock_.empty() && obj != cells.value)))
                lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
        if (i >= count)
            continue;
        const int row = first + i;
        if (!stock_.empty()) {
            SetStockRow(cells, list_body_, row);
            continue;
        }
        const size_t start = starts_[row];
        size_t end = row + 1 < total ? starts_[row + 1] : text_.size();
        while (end > start &&
               (text_[end - 1] == '\r' || text_[end - 1] == '\n' || text_[end - 1] == ' '))
            --end;
        Cell(cells.value, list_body_, text_.substr(start, end - start).c_str(), 8, row * line,
             width_ - 16, line, candidates_ || row == 0 ? accent : lv_color_hex(palette().text),
             row % 2 == 0, state_.night);
    }
}
