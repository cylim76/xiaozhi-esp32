#include "text_chat_server.h"

#include "application.h"

#include <cJSON.h>
#include <esp_log.h>

#include <cstdlib>
#include <cstring>

namespace {

constexpr size_t kMaxTextInputBytes = 1024;
constexpr size_t kMaxSocketCount = 7;
constexpr char kIndexHtml[] = R"html(<!doctype html>
<html lang="zh-CN">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width,initial-scale=1">
  <title>小智机器人</title>
  <style>
    :root{color-scheme:light dark;font-family:system-ui,-apple-system,"Microsoft YaHei",sans-serif}
    body{margin:0;background:#f4f6f8;color:#18212b}.app{max-width:760px;height:100dvh;margin:auto;display:flex;flex-direction:column;background:#fff}
    header{padding:16px 20px;border-bottom:1px solid #e5e9ee;display:flex;justify-content:space-between;align-items:center}h1{font-size:19px;margin:0}.state{font-size:13px;color:#667085}.online{color:#17803d}
    #messages{flex:1;overflow:auto;padding:18px;display:flex;flex-direction:column;gap:12px}.msg{max-width:82%;padding:10px 13px;border-radius:14px;line-height:1.55;white-space:pre-wrap;word-break:break-word}.assistant{align-self:flex-start;background:#edf1f5}.user{align-self:flex-end;background:#1677ff;color:#fff}.system{align-self:center;background:transparent;color:#7b8490;font-size:13px;text-align:center}
    form{display:flex;gap:10px;padding:14px;border-top:1px solid #e5e9ee}textarea{flex:1;resize:none;min-height:44px;max-height:120px;padding:11px;border:1px solid #ccd3db;border-radius:11px;font:inherit}button{width:76px;border:0;border-radius:11px;background:#1677ff;color:white;font-weight:600}button:disabled{opacity:.45}
    @media(prefers-color-scheme:dark){body{background:#101418;color:#e8edf2}.app{background:#161b21}header,form{border-color:#303740}.assistant{background:#252c34}textarea{background:#20262d;color:#fff;border-color:#3d4650}}
  </style>
</head>
<body><main class="app"><header><h1>小智机器人 · 文字对话</h1><span id="state" class="state">正在连接…</span></header><section id="messages"><div class="msg system">此页面直接使用机器人当前绑定的小智智能体。</div></section><form id="form"><textarea id="input" maxlength="1024" placeholder="输入消息，Enter 发送，Shift+Enter 换行"></textarea><button id="send" disabled>发送</button></form></main>
<script>
const box=document.querySelector('#messages'),input=document.querySelector('#input'),button=document.querySelector('#send'),state=document.querySelector('#state');let ws,last={role:'',text:'',at:0};
function add(role,text){const now=Date.now();if(last.role===role&&last.text===text&&now-last.at<2500)return;last={role,text,at:now};const el=document.createElement('div');el.className='msg '+role;el.textContent=text;box.append(el);box.scrollTop=box.scrollHeight}
function connect(){ws=new WebSocket(`ws://${location.host}/ws`);ws.onopen=()=>{state.textContent='已连接';state.classList.add('online');button.disabled=false};ws.onclose=()=>{state.textContent='连接断开，正在重试…';state.classList.remove('online');button.disabled=true;setTimeout(connect,1500)};ws.onerror=()=>ws.close();ws.onmessage=e=>{try{const m=JSON.parse(e.data);if(m.text)add(m.role||'system',m.text)}catch{}}}
document.querySelector('#form').onsubmit=e=>{e.preventDefault();const text=input.value.trim();if(!text||ws.readyState!==1)return;ws.send(JSON.stringify({type:'chat',text}));add('user',text);input.value='';input.focus()};input.onkeydown=e=>{if(e.key==='Enter'&&!e.shiftKey){e.preventDefault();button.click()}};connect();
</script></body></html>)html";

const char* TAG = "TextChatServer";

struct BroadcastPayload {
    httpd_handle_t server;
    char* json;
    size_t length;
};

std::string TrimText(const char* text) {
    std::string value = text == nullptr ? "" : text;
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

}  // namespace

TextChatServer& TextChatServer::GetInstance() {
    static TextChatServer instance;
    return instance;
}

esp_err_t TextChatServer::IndexHandler(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, kIndexHtml, HTTPD_RESP_USE_STRLEN);
}

esp_err_t TextChatServer::WebSocketHandler(httpd_req_t* req) {
    if (req->method == HTTP_GET) {
        return ESP_OK;
    }

    httpd_ws_frame_t frame = {};
    frame.type = HTTPD_WS_TYPE_TEXT;
    esp_err_t result = httpd_ws_recv_frame(req, &frame, 0);
    if (result != ESP_OK) {
        return result;
    }
    if (frame.type == HTTPD_WS_TYPE_CLOSE) {
        return ESP_OK;
    }
    if (frame.type != HTTPD_WS_TYPE_TEXT || frame.len == 0 || frame.len > kMaxTextInputBytes + 128) {
        return ESP_ERR_INVALID_SIZE;
    }

    char* buffer = static_cast<char*>(calloc(1, frame.len + 1));
    if (buffer == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    frame.payload = reinterpret_cast<uint8_t*>(buffer);
    result = httpd_ws_recv_frame(req, &frame, frame.len);
    if (result != ESP_OK) {
        free(buffer);
        return result;
    }

    cJSON* root = cJSON_ParseWithLength(buffer, frame.len);
    free(buffer);
    if (root == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    const cJSON* type = cJSON_GetObjectItem(root, "type");
    const cJSON* text = cJSON_GetObjectItem(root, "text");
    if (!cJSON_IsString(type) || strcmp(type->valuestring, "chat") != 0 || !cJSON_IsString(text)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }

    std::string message = TrimText(text->valuestring);
    cJSON_Delete(root);
    if (message.empty() || message.size() > kMaxTextInputBytes) {
        return ESP_ERR_INVALID_SIZE;
    }

    GetInstance().PublishMessage("user", message);
    Application::GetInstance().SendTextInput(std::move(message));
    return ESP_OK;
}

bool TextChatServer::Start(uint16_t port) {
    if (server_handle_ != nullptr) {
        return true;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = port;
    config.ctrl_port = 32771;
    config.max_open_sockets = kMaxSocketCount;
    config.stack_size = 6144;

    if (httpd_start(&server_handle_, &config) != ESP_OK) {
        server_handle_ = nullptr;
        ESP_LOGE(TAG, "Failed to start text chat server");
        return false;
    }

    const httpd_uri_t index_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = IndexHandler,
        .user_ctx = nullptr,
    };
    const httpd_uri_t websocket_uri = {
        .uri = "/ws",
        .method = HTTP_GET,
        .handler = WebSocketHandler,
        .user_ctx = nullptr,
        .is_websocket = true,
    };
    if (httpd_register_uri_handler(server_handle_, &index_uri) != ESP_OK ||
        httpd_register_uri_handler(server_handle_, &websocket_uri) != ESP_OK) {
        httpd_stop(server_handle_);
        server_handle_ = nullptr;
        ESP_LOGE(TAG, "Failed to register text chat handlers");
        return false;
    }

    ESP_LOGI(TAG, "Text chat page started on port %u", port);
    return true;
}

void TextChatServer::BroadcastJob(void* arg) {
    BroadcastPayload* payload = static_cast<BroadcastPayload*>(arg);
    size_t client_count = kMaxSocketCount;
    int client_fds[kMaxSocketCount] = {};
    if (httpd_get_client_list(payload->server, &client_count, client_fds) == ESP_OK) {
        httpd_ws_frame_t frame = {};
        frame.type = HTTPD_WS_TYPE_TEXT;
        frame.payload = reinterpret_cast<uint8_t*>(payload->json);
        frame.len = payload->length;
        frame.final = true;
        for (size_t i = 0; i < client_count; ++i) {
            if (httpd_ws_get_fd_info(payload->server, client_fds[i]) == HTTPD_WS_CLIENT_WEBSOCKET) {
                httpd_ws_send_frame_async(payload->server, client_fds[i], &frame);
            }
        }
    }
    free(payload->json);
    free(payload);
}

void TextChatServer::PublishMessage(const char* role, const std::string& text) {
    if (server_handle_ == nullptr || role == nullptr || text.empty()) {
        return;
    }

    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return;
    }
    cJSON_AddStringToObject(root, "role", role);
    cJSON_AddStringToObject(root, "text", text.c_str());
    char* json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == nullptr) {
        return;
    }

    BroadcastPayload* payload = static_cast<BroadcastPayload*>(malloc(sizeof(BroadcastPayload)));
    if (payload == nullptr) {
        cJSON_free(json);
        return;
    }
    payload->server = server_handle_;
    payload->json = json;
    payload->length = strlen(json);
    if (httpd_queue_work(server_handle_, BroadcastJob, payload) != ESP_OK) {
        cJSON_free(json);
        free(payload);
    }
}
