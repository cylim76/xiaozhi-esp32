#include "text_chat_server.h"

#include "application.h"
#include "audio/wake_word_settings.h"
#include "audio_codec.h"
#include "board.h"
#include "light_gateway_controller.h"

#include <esp_log.h>
#include <cJSON.h>
#include <wifi_manager.h>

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
  <title>AI机器人</title>
  <style>
    :root{color-scheme:light dark;font-family:system-ui,-apple-system,"Microsoft YaHei",sans-serif}
    body{margin:0;background:#f4f6f8;color:#18212b}.app{max-width:760px;height:100dvh;margin:auto;display:flex;flex-direction:column;background:#fff}
    header{padding:14px 18px;border-bottom:1px solid #e5e9ee;display:flex;justify-content:space-between;align-items:center;gap:12px}h1{font-size:19px;margin:0}.header-tools{display:flex;align-items:center;gap:8px}.state{font-size:13px;color:#667085;display:inline-flex;align-items:center;gap:6px}.state::before{content:"";width:8px;height:8px;border-radius:50%;background:#d99a00;box-shadow:0 0 0 2px rgba(217,154,0,.14)}.state.online{color:#17803d}.state.online::before{background:#18a957;box-shadow:0 0 0 2px rgba(24,169,87,.14)}.state.offline{color:#b42318}.state.offline::before{background:#d92d20;box-shadow:0 0 0 2px rgba(217,45,32,.14)}
    #messages{flex:1;overflow:auto;padding:18px;display:flex;flex-direction:column;gap:12px}.msg{max-width:82%;padding:10px 13px;border-radius:14px;line-height:1.55;white-space:pre-wrap;word-break:break-word}.assistant{align-self:flex-start;background:#edf1f5}.user{align-self:flex-end;background:#1677ff;color:#fff}.system{align-self:center;background:transparent;color:#7b8490;font-size:13px;text-align:center}
    form{display:flex;gap:10px;padding:14px;border-top:1px solid #e5e9ee}textarea{flex:1;resize:none;min-height:44px;max-height:120px;padding:11px;border:1px solid #ccd3db;border-radius:11px;font:inherit}button{border:0;border-radius:9px;background:#1677ff;color:white;font-weight:600;padding:9px 12px}button:disabled{opacity:.45}form button{width:76px;border-radius:11px}.secondary{background:#e8eef7;color:#24527a;font-size:12px}.icon-button{width:36px;height:36px;padding:0;display:inline-flex;align-items:center;justify-content:center;font-size:20px;line-height:1}.icon-button[aria-pressed="true"]{background:#b42318;color:#fff}.stop-button.working{background:#d99a00;color:#fff}.stop-button.working:disabled{opacity:1}.gateway{padding:14px 18px;max-height:58dvh;overflow:auto;background:#f8fafc;border-bottom:1px solid #e5e9ee}.gateway-grid{display:grid;grid-template-columns:1fr;gap:9px}.gateway label{font-size:12px;color:#667085}.gateway input{box-sizing:border-box;width:100%;margin-top:4px;padding:9px;border:1px solid #ccd3db;border-radius:8px;font:inherit}.gateway-actions{display:flex;align-items:center;gap:8px}.gateway-result{font-size:12px;color:#667085;white-space:pre-wrap;word-break:break-word}.danger{background:#b42318}.check{display:flex;align-items:center;gap:6px}.check input{width:auto;margin:0}
    .gateway select{box-sizing:border-box;width:100%;margin-top:4px;padding:9px;border:1px solid #ccd3db;border-radius:8px;font:inherit;background:#fff}.hint{font-size:12px;color:#667085}.volume-row{display:flex;align-items:center;gap:12px}.gateway .volume-row input[type="range"]{flex:1;width:auto;margin:0;padding:0;border:0}.volume-value{min-width:3.5em;text-align:right;font-weight:700;font-variant-numeric:tabular-nums}
    .settings-tabs{display:flex;flex-wrap:wrap;gap:6px;margin-bottom:12px}
    .settings-tabs [role="tab"][aria-selected="true"]{background:#1677ff;color:#fff}
    .gateway-grid[hidden]{display:none}
    @media(max-width:480px){header{padding:10px 12px;gap:6px}h1{font-size:16px}.header-tools{gap:5px}.icon-button{width:32px;height:32px;font-size:18px}.state{font-size:0;gap:0}}
    @media(prefers-color-scheme:dark){body{background:#101418;color:#e8edf2}.app{background:#161b21}header,form,.gateway{border-color:#303740}.gateway{background:#1d232a}.assistant{background:#252c34}textarea,.gateway input,.gateway select{background:#20262d;color:#fff;border-color:#3d4650}.secondary{background:#293544;color:#b9d8f4}}
  </style>
</head>
<body><main class="app"><header><h1>AI机器人</h1><div class="header-tools"><span id="state" class="state">连接中</span><button id="stopAll" class="secondary icon-button stop-button" type="button" title="结束当前任务并恢复待命" aria-label="结束当前任务并恢复待命" disabled>⏹</button><button id="standbyToggle" class="secondary icon-button" type="button" title="进入待机" aria-label="进入待机" aria-pressed="false" disabled>🎙</button><button id="muteToggle" class="secondary icon-button" type="button" title="静音" aria-label="静音" aria-pressed="false" disabled>🔊</button><button id="gatewayToggle" aria-controls="gateway" aria-expanded="false" class="secondary icon-button" type="button" title="设置" aria-label="设置">⚙</button></div></header>
<section id="gateway" class="gateway" hidden>
  <div class="settings-tabs" role="tablist" aria-label="设置">
    <button id="volumeTab" class="secondary" type="button" role="tab" aria-controls="volumePanel" aria-selected="true">音量</button>
    <button id="wakeTab" class="secondary" type="button" role="tab" aria-controls="wakePanel" aria-selected="false" tabindex="-1">唤醒</button>
    <button id="zigbeeTab" class="secondary" type="button" role="tab" aria-controls="zigbeePanel" aria-selected="false" tabindex="-1">Zigbee 网关</button>
  </div>
  <div id="volumePanel" class="gateway-grid" role="tabpanel" aria-labelledby="volumeTab"><div class="volume-row"><input id="volumeSlider" type="range" min="0" max="100" step="1" value="70" aria-label="扬声器音量" disabled><span id="volumeValue" class="volume-value">70%</span></div><div class="hint">0% 等同静音；调到大于 0% 会自动解除静音。</div>
  </div>
  <div id="wakePanel" class="gateway-grid" role="tabpanel" aria-labelledby="wakeTab" hidden><label>启用的离线唤醒词<select id="wakeWordMode"><option value="both">你好小智 + Hi ESP</option><option value="chinese">仅“你好小智”</option><option value="english">仅“Hi ESP”</option></select></label><div class="gateway-actions"><button id="wakeWordSave" type="button">保存唤醒词</button></div><div id="wakeWordResult" class="gateway-result">正在读取唤醒词设置…</div><div class="hint">修改后立即生效，断电重启后仍会保留。</div>
  </div>
  <div id="zigbeePanel" class="gateway-grid" role="tabpanel" aria-labelledby="zigbeeTab" hidden><label>网关地址<input id="gatewayUrl" maxlength="96" value="http://192.168.1.195"></label><label>局域网 API 密钥<input id="gatewayToken" type="password" maxlength="64" autocomplete="new-password" placeholder="已配置时留空表示保留原密钥"></label><label>配置验证码（长按小智 BOOT 键，在屏幕上查看，60 秒内有效）<input id="gatewayCode" type="password" maxlength="8" autocomplete="off"></label><label class="check"><input id="gatewayClear" type="checkbox">清除已保存的密钥</label><div class="gateway-actions"><button id="gatewaySave" type="button">保存网关</button><button id="gatewayTest" class="secondary" type="button">测试/读取状态</button></div><div id="gatewayResult" class="gateway-result">正在读取配置…</div>
  </div>
</section>
<section id="messages"><div class="msg system">此页面直接使用机器人当前绑定的小智智能体。</div></section><form id="form"><textarea id="input" maxlength="1024" placeholder="输入消息，Enter 发送，Shift+Enter 换行"></textarea><button id="send" disabled>发送</button></form></main>
<script>
const box=document.querySelector('#messages'),input=document.querySelector('#input'),button=document.querySelector('#send'),state=document.querySelector('#state'),gateway=document.querySelector('#gateway'),gatewayResult=document.querySelector('#gatewayResult'),stopButton=document.querySelector('#stopAll'),standbyButton=document.querySelector('#standbyToggle'),muteButton=document.querySelector('#muteToggle'),volumeSlider=document.querySelector('#volumeSlider'),volumeValue=document.querySelector('#volumeValue'),wakeWordSelect=document.querySelector('#wakeWordMode'),wakeWordResult=document.querySelector('#wakeWordResult');let ws,assistantReply=null,audioMuted=false,microphoneStandby=false,last={role:'',text:'',at:0};
function appendBubble(role,text){
    const el=document.createElement('div');
    el.className='msg '+role;
    el.textContent=text;
    box.append(el);
    return el;
}
function add(role,text){
    assistantReply=null;
    const now=Date.now();
    if(last.role===role&&last.text===text&&now-last.at<2500)return;
    last={role,text,at:now};
    appendBubble(role,text);
    box.scrollTop=box.scrollHeight;
}
function appendAssistantText(text){
    if(!assistantReply){
        assistantReply=appendBubble('assistant',text);
    }else{
        const previous=assistantReply.textContent;
        if(/\d\.\s*$/.test(previous)&&/^\s*\d/.test(text)){
            assistantReply.textContent=previous.trimEnd()+text.trimStart();
        }else{
            const space=/[A-Za-z0-9.,!?]$/.test(previous)&&/^[A-Za-z0-9]/.test(text)?' ':'';
            assistantReply.textContent=previous+space+text;
        }
    }
    box.scrollTop=box.scrollHeight;
}
function setStopWorking(working){
    stopButton.disabled=working||!ws||ws.readyState!==1;
    stopButton.classList.toggle('working',working);
    stopButton.textContent=working?'…':'⏹';
    stopButton.title=working?'正在结束当前任务…':'结束当前任务并恢复待命';
    stopButton.setAttribute('aria-label',stopButton.title);
}
function receiveMessage(message){
    if(message.type==='stop_state'){
        setStopWorking(message.working===true);
        if(typeof message.message==='string'&&message.message)add('system',message.message);
        return;
    }
    if(message.type==='microphone_state'){
        standbyButton.disabled=false;
        if(message.error){add('system','待机设置失败：'+message.error);return;}
        microphoneStandby=message.standby===true;
        standbyButton.textContent=microphoneStandby?'⏸':'🎙';
        standbyButton.title=microphoneStandby?'恢复监听':'进入待机';
        standbyButton.setAttribute('aria-label',standbyButton.title);
        standbyButton.setAttribute('aria-pressed',String(microphoneStandby));
        return;
    }
    if(message.type==='wake_word_state'){
        document.querySelector('#wakeWordSave').disabled=false;
        if(message.error){wakeWordResult.textContent='唤醒词设置失败：'+message.error;return;}
        if(['both','chinese','english'].includes(message.mode))wakeWordSelect.value=message.mode;
        const labels={both:'“你好小智”和“Hi ESP”均可唤醒',chinese:'仅“你好小智”可以唤醒',english:'仅“Hi ESP”可以唤醒'};
        wakeWordResult.textContent=labels[message.mode]||'唤醒词状态未知';
        return;
    }
    if(message.type==='audio_state'){
        muteButton.disabled=false;
        volumeSlider.disabled=false;
        if(message.error){add('system','音频设置失败：'+message.error);return;}
        if(Number.isFinite(message.volume)){
            const volume=Math.max(0,Math.min(100,Math.round(message.volume)));
            volumeSlider.value=String(volume);
            volumeValue.textContent=volume+'%';
        }
        audioMuted=message.muted===true;
        muteButton.textContent=audioMuted?'🔇':'🔊';
        muteButton.title=audioMuted?'解除静音':'静音';
        muteButton.setAttribute('aria-label',muteButton.title);
        muteButton.setAttribute('aria-pressed',String(audioMuted));
        return;
    }
    if(message.role==='assistant'){
        if(message.event==='start'||message.event==='stop')assistantReply=null;
        else if(typeof message.text==='string'&&message.text){
            // The service can send MCP call markers as assistant subtitle text.
            if(!/^\s*[%％]\s*self(?:\.[a-zA-Z0-9_-]+)+/.test(message.text)){
                appendAssistantText(message.text);
            }
        }
    }else if(message.text){
        add(message.role||'system',message.text);
    }
}
function connect(){
    ws=new WebSocket(`ws://${location.host}/ws`);
    ws.onopen=()=>{state.textContent='已连接';state.classList.add('online');state.classList.remove('offline');button.disabled=false;ws.send(JSON.stringify({type:'audio_state'}));ws.send(JSON.stringify({type:'microphone_state'}));ws.send(JSON.stringify({type:'wake_word_state'}));ws.send(JSON.stringify({type:'stop_state'}))};
    ws.onclose=()=>{assistantReply=null;state.textContent='已断网';state.classList.remove('online');state.classList.add('offline');button.disabled=true;stopButton.disabled=true;standbyButton.disabled=true;muteButton.disabled=true;volumeSlider.disabled=true;setTimeout(connect,1500)};
    ws.onerror=()=>ws.close();
    ws.onmessage=e=>{try{receiveMessage(JSON.parse(e.data))}catch{}};
}
async function gatewayApi(path,options){const r=await fetch(path,options),text=await r.text();let data;try{data=JSON.parse(text)}catch{data={error:text||`HTTP ${r.status}`}}if(!r.ok||data.ok===false)throw new Error(data.error||data.message||`HTTP ${r.status}`);return data}
async function loadGateway(){try{const x=await gatewayApi('/api/gateway/config');document.querySelector('#gatewayUrl').value=x.base_url;gatewayResult.textContent=x.token_configured?'API 密钥已配置（不会回显）':'尚未配置 API 密钥'}catch(e){gatewayResult.textContent='读取失败：'+e.message}}
const settingsToggle = document.querySelector('#gatewayToggle');
const settingsTabs = Array.from(gateway.querySelectorAll('[role="tab"]'));
function selectSettingsTab(selectedTab) {
    for (const tab of settingsTabs) {
        const selected = tab === selectedTab;
        tab.setAttribute('aria-selected', String(selected));
        tab.tabIndex = selected ? 0 : -1;
        document.getElementById(tab.getAttribute('aria-controls')).hidden = !selected;
    }
}
settingsTabs.forEach((tab, index) => {
    tab.onclick = () => selectSettingsTab(tab);
    tab.onkeydown = event => {
        let next;
        switch (event.key) {
            case 'ArrowLeft': next = (index + settingsTabs.length - 1) % settingsTabs.length; break;
            case 'ArrowRight': next = (index + 1) % settingsTabs.length; break;
            case 'Home': next = 0; break;
            case 'End': next = settingsTabs.length - 1; break;
            default: return;
        }
        event.preventDefault();
        selectSettingsTab(settingsTabs[next]);
        settingsTabs[next].focus();
    };
});
settingsToggle.onclick = () => {
    gateway.hidden = !gateway.hidden;
    settingsToggle.setAttribute('aria-expanded', String(!gateway.hidden));
    if (!gateway.hidden) loadGateway();
};
document.querySelector('#wakeWordSave').onclick=()=>{if(!ws||ws.readyState!==1)return;document.querySelector('#wakeWordSave').disabled=true;wakeWordResult.textContent='正在保存…';ws.send(JSON.stringify({type:'set_wake_word_mode',mode:wakeWordSelect.value}))};
document.querySelector('#gatewaySave').onclick=async()=>{gatewayResult.textContent='正在保存…';try{const body={base_url:document.querySelector('#gatewayUrl').value.trim(),token:document.querySelector('#gatewayToken').value.trim(),authorization:document.querySelector('#gatewayCode').value.trim(),clear_token:document.querySelector('#gatewayClear').checked};await gatewayApi('/api/gateway/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)});document.querySelector('#gatewayToken').value='';document.querySelector('#gatewayClear').checked=false;gatewayResult.textContent='保存成功';await loadGateway()}catch(e){gatewayResult.textContent='保存失败：'+e.message}finally{document.querySelector('#gatewayCode').value=''}};
document.querySelector('#gatewayTest').onclick=async()=>{gatewayResult.textContent='正在连接网关…';try{const x=await gatewayApi('/api/gateway/status');gatewayResult.textContent=JSON.stringify(x,null,2)}catch(e){gatewayResult.textContent='连接失败：'+e.message}};
muteButton.onclick=()=>{if(!ws||ws.readyState!==1)return;muteButton.disabled=true;ws.send(JSON.stringify({type:'set_muted',muted:!audioMuted}));setTimeout(()=>{if(muteButton.disabled&&ws.readyState===1)ws.send(JSON.stringify({type:'audio_state'}))},1000)};
stopButton.onclick=()=>{if(!ws||ws.readyState!==1)return;setStopWorking(true);ws.send(JSON.stringify({type:'stop_current'}));setTimeout(()=>{if(stopButton.disabled&&ws.readyState===1)ws.send(JSON.stringify({type:'stop_state'}))},1500)};
standbyButton.onclick=()=>{if(!ws||ws.readyState!==1)return;standbyButton.disabled=true;ws.send(JSON.stringify({type:'set_microphone_standby',standby:!microphoneStandby}));setTimeout(()=>{if(standbyButton.disabled&&ws.readyState===1)ws.send(JSON.stringify({type:'microphone_state'}))},1000)};
volumeSlider.oninput=()=>{volumeValue.textContent=volumeSlider.value+'%'};
volumeSlider.onchange=()=>{if(!ws||ws.readyState!==1)return;const volume=Number(volumeSlider.value);volumeSlider.disabled=true;ws.send(JSON.stringify({type:'set_volume',volume}));setTimeout(()=>{if(volumeSlider.disabled&&ws.readyState===1)ws.send(JSON.stringify({type:'audio_state'}))},1000)};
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
    if (!cJSON_IsString(type)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }

    if (strcmp(type->valuestring, "audio_state") == 0) {
        cJSON_Delete(root);
        Application::GetInstance().Schedule(
            []() { TextChatServer::GetInstance().PublishAudioState(); });
        return ESP_OK;
    }

    if (strcmp(type->valuestring, "microphone_state") == 0) {
        cJSON_Delete(root);
        GetInstance().PublishMicrophoneState();
        return ESP_OK;
    }

    if (strcmp(type->valuestring, "stop_state") == 0) {
        cJSON_Delete(root);
        GetInstance().PublishStopState();
        return ESP_OK;
    }

    if (strcmp(type->valuestring, "wake_word_state") == 0) {
        cJSON_Delete(root);
        GetInstance().PublishWakeWordState();
        return ESP_OK;
    }

    if (strcmp(type->valuestring, "set_wake_word_mode") == 0) {
        const cJSON* mode = cJSON_GetObjectItem(root, "mode");
        if (!cJSON_IsString(mode)) {
            cJSON_Delete(root);
            return ESP_ERR_INVALID_ARG;
        }
        const std::string mode_name = mode->valuestring;
        cJSON_Delete(root);
        if (!WakeWordSettings::GetInstance().SetModeName(mode_name)) {
            GetInstance().PublishWakeWordState("无效的唤醒词模式");
            return ESP_OK;
        }
        GetInstance().PublishWakeWordState();
        return ESP_OK;
    }

    if (strcmp(type->valuestring, "set_muted") == 0) {
        const cJSON* muted = cJSON_GetObjectItem(root, "muted");
        if (!cJSON_IsBool(muted)) {
            cJSON_Delete(root);
            return ESP_ERR_INVALID_ARG;
        }
        const bool should_mute = cJSON_IsTrue(muted);
        cJSON_Delete(root);
        Application::GetInstance().Schedule([should_mute]() {
            TextChatServer::GetInstance().SetMuted(should_mute);
        });
        return ESP_OK;
    }

    if (strcmp(type->valuestring, "set_microphone_standby") == 0) {
        const cJSON* standby = cJSON_GetObjectItem(root, "standby");
        if (!cJSON_IsBool(standby)) {
            cJSON_Delete(root);
            return ESP_ERR_INVALID_ARG;
        }
        const bool should_standby = cJSON_IsTrue(standby);
        cJSON_Delete(root);
        Application::GetInstance().Schedule([should_standby]() {
            TextChatServer::GetInstance().SetMicrophoneStandby(should_standby);
        });
        return ESP_OK;
    }

    if (strcmp(type->valuestring, "stop_current") == 0 ||
        strcmp(type->valuestring, "stop_and_rest") == 0) {
        cJSON_Delete(root);
        GetInstance().StopCurrentAndReturnToIdle();
        return ESP_OK;
    }

    if (strcmp(type->valuestring, "set_volume") == 0) {
        const cJSON* volume = cJSON_GetObjectItem(root, "volume");
        if (!cJSON_IsNumber(volume) || volume->valuedouble < 0 || volume->valuedouble > 100 ||
            volume->valuedouble != volume->valueint) {
            cJSON_Delete(root);
            return ESP_ERR_INVALID_ARG;
        }
        const int output_volume = volume->valueint;
        cJSON_Delete(root);
        Application::GetInstance().Schedule([output_volume]() {
            TextChatServer::GetInstance().SetVolume(output_volume);
        });
        return ESP_OK;
    }

    const cJSON* text = cJSON_GetObjectItem(root, "text");
    if (strcmp(type->valuestring, "chat") != 0 || !cJSON_IsString(text)) {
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

esp_err_t TextChatServer::GatewayConfigGetHandler(httpd_req_t* req) {
    std::string response = LightGatewayController::GetInstance().GetPublicConfigJson();
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, response.c_str(), response.size());
}

esp_err_t TextChatServer::GatewayConfigPostHandler(httpd_req_t* req) {
    if (req->content_len <= 0 || req->content_len > 512) {
        httpd_resp_set_status(req, "413 Payload Too Large");
        return httpd_resp_sendstr(req, R"({"ok":false,"error":"配置内容过大"})");
    }
    char* buffer = static_cast<char*>(calloc(1, req->content_len + 1));
    if (buffer == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    size_t received = 0;
    while (received < req->content_len) {
        int length = httpd_req_recv(req, buffer + received, req->content_len - received);
        if (length <= 0) {
            free(buffer);
            return ESP_FAIL;
        }
        received += static_cast<size_t>(length);
    }
    cJSON* root = cJSON_ParseWithLength(buffer, received);
    free(buffer);
    const cJSON* base_url = root ? cJSON_GetObjectItem(root, "base_url") : nullptr;
    const cJSON* token = root ? cJSON_GetObjectItem(root, "token") : nullptr;
    const cJSON* authorization =
        root ? cJSON_GetObjectItemCaseSensitive(root, "authorization") : nullptr;
    const cJSON* clear_token = root ? cJSON_GetObjectItem(root, "clear_token") : nullptr;
    if (!cJSON_IsString(base_url) || (token != nullptr && !cJSON_IsString(token)) ||
        (clear_token != nullptr && !cJSON_IsBool(clear_token))) {
        cJSON_Delete(root);
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, R"({"ok":false,"error":"无效的网关配置"})");
    }
    auto& gateway = LightGatewayController::GetInstance();
    if (!cJSON_IsString(authorization) ||
        !gateway.AuthorizeConfigUpdate(authorization->valuestring)) {
        cJSON_Delete(root);
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(
            req, R"({"ok":false,"error":"验证码无效或已过期，请长按小智 BOOT 键获取验证码"})");
    }
    auto result =
        gateway.UpdateConfig(base_url->valuestring, cJSON_IsString(token) ? token->valuestring : "",
                             cJSON_IsTrue(clear_token));
    cJSON_Delete(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (!result) {
        cJSON* error = cJSON_CreateObject();
        cJSON_AddFalseToObject(error, "ok");
        cJSON_AddStringToObject(error, "error", result.error().c_str());
        char* text = cJSON_PrintUnformatted(error);
        cJSON_Delete(error);
        httpd_resp_set_status(req, "400 Bad Request");
        esp_err_t send_result =
            text ? httpd_resp_sendstr(req, text) : httpd_resp_send_500(req);
        cJSON_free(text);
        return send_result;
    }
    return httpd_resp_sendstr(req, R"({"ok":true})");
}

esp_err_t TextChatServer::GatewayStatusHandler(httpd_req_t* req) {
    auto result = LightGatewayController::GetInstance().GetStatus();
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (result) {
        return httpd_resp_send(req, result->c_str(), result->size());
    }
    cJSON* error = cJSON_CreateObject();
    cJSON_AddFalseToObject(error, "ok");
    cJSON_AddStringToObject(error, "error", result.error().c_str());
    char* text = cJSON_PrintUnformatted(error);
    cJSON_Delete(error);
    httpd_resp_set_status(req, "502 Bad Gateway");
    esp_err_t send_result = text ? httpd_resp_sendstr(req, text) : httpd_resp_send_500(req);
    cJSON_free(text);
    return send_result;
}

bool TextChatServer::Start(uint16_t port) {
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    if (server_handle_ != nullptr) {
        return true;
    }

    auto& wifi = WifiManager::GetInstance();
    if (wifi.IsConfigMode() || !wifi.IsConnected()) {
        return false;
    }

    httpd_handle_t server = nullptr;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = port;
    config.ctrl_port = 32771;
    config.max_open_sockets = kMaxSocketCount;
    config.stack_size = 6144;

    if (httpd_start(&server, &config) != ESP_OK) {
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
    const httpd_uri_t gateway_config_get_uri = {
        .uri = "/api/gateway/config",
        .method = HTTP_GET,
        .handler = GatewayConfigGetHandler,
        .user_ctx = nullptr,
    };
    const httpd_uri_t gateway_config_post_uri = {
        .uri = "/api/gateway/config",
        .method = HTTP_POST,
        .handler = GatewayConfigPostHandler,
        .user_ctx = nullptr,
    };
    const httpd_uri_t gateway_status_uri = {
        .uri = "/api/gateway/status",
        .method = HTTP_GET,
        .handler = GatewayStatusHandler,
        .user_ctx = nullptr,
    };
    if (httpd_register_uri_handler(server, &index_uri) != ESP_OK ||
        httpd_register_uri_handler(server, &websocket_uri) != ESP_OK ||
        httpd_register_uri_handler(server, &gateway_config_get_uri) != ESP_OK ||
        httpd_register_uri_handler(server, &gateway_config_post_uri) != ESP_OK ||
        httpd_register_uri_handler(server, &gateway_status_uri) != ESP_OK) {
        httpd_stop(server);
        ESP_LOGE(TAG, "Failed to register text chat handlers");
        return false;
    }

    {
        std::lock_guard broadcast_lock(broadcast_mutex_);
        server_handle_ = server;
    }
    ESP_LOGI(TAG, "Text chat page started on port %u", port);
    return true;
}

bool TextChatServer::Stop() {
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    httpd_handle_t server;
    {
        std::lock_guard broadcast_lock(broadcast_mutex_);
        server = server_handle_;
        server_handle_ = nullptr;
    }
    if (server == nullptr) {
        return true;
    }

    // In-flight handlers can publish while the HTTP server stops.
    const auto err = httpd_stop(server);
    if (err != ESP_OK) {
        std::lock_guard broadcast_lock(broadcast_mutex_);
        server_handle_ = server;
        ESP_LOGE(TAG, "Failed to stop text chat server: %s", esp_err_to_name(err));
        return false;
    }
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
    cJSON_free(payload->json);
    free(payload);
}

void TextChatServer::QueueBroadcast(char* json) {
    std::lock_guard broadcast_lock(broadcast_mutex_);
    if (server_handle_ == nullptr) {
        cJSON_free(json);
        return;
    }

    auto* payload = static_cast<BroadcastPayload*>(malloc(sizeof(BroadcastPayload)));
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

void TextChatServer::PublishMessage(const char* role, const std::string& text, const char* event) {
    if (role == nullptr || (text.empty() && event == nullptr)) {
        return;
    }

    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return;
    }
    cJSON_AddStringToObject(root, "role", role);
    if (event != nullptr) {
        cJSON_AddStringToObject(root, "event", event);
    } else {
        cJSON_AddStringToObject(root, "text", text.c_str());
    }
    char* json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == nullptr) {
        return;
    }

    QueueBroadcast(json);
}

void TextChatServer::SetMuted(bool muted) {
    AudioCodec* codec = Board::GetInstance().GetAudioCodec();
    if (codec == nullptr) {
        PublishAudioState("当前硬件没有可用的音频输出");
        return;
    }

    const int current_volume = codec->output_volume();
    if (muted) {
        if (current_volume > 0) {
            unmuted_volume_ = current_volume;
            codec->SetOutputVolume(0);
        }
    } else if (current_volume == 0) {
        const int restored_volume =
            unmuted_volume_ < 1 ? 1 : (unmuted_volume_ > 100 ? 100 : unmuted_volume_);
        codec->SetOutputVolume(restored_volume);
    }

    PublishAudioState();
}

void TextChatServer::SetVolume(int volume) {
    AudioCodec* codec = Board::GetInstance().GetAudioCodec();
    if (codec == nullptr) {
        PublishAudioState("当前硬件没有可用的音频输出");
        return;
    }

    const int safe_volume = volume < 0 ? 0 : (volume > 100 ? 100 : volume);
    codec->SetOutputVolume(safe_volume);
    if (safe_volume > 0) {
        unmuted_volume_ = safe_volume;
    }
    PublishAudioState();
}

void TextChatServer::SetMicrophoneStandby(bool standby) {
    Application::GetInstance().SetMicrophoneStandby(standby);
    PublishMicrophoneState();
}

void TextChatServer::StopCurrentAndReturnToIdle() {
    if (stop_in_progress_.exchange(true)) {
        PublishStopState();
        return;
    }
    PublishStopState();

    Application::GetInstance().Schedule([]() {
        auto& app = Application::GetInstance();
        // The stop button behaves like a session reset: it always restores wake-word listening,
        // even when the microphone had previously been placed in manual standby.
        app.SetMicrophoneStandby(false);
        app.StopCurrentPlayback(false);

        // Run completion on the next main-loop turn. A pending state-change event is processed
        // first, so the idle handler has already restored the wake-word detector when the page
        // changes the button back from "working" to normal.
        app.Schedule([]() { TextChatServer::GetInstance().FinishStopCurrent(); });
    });
}

void TextChatServer::FinishStopCurrent() {
    auto& app = Application::GetInstance();
    stop_in_progress_.store(false);
    PublishMicrophoneState();
    if (app.GetDeviceState() == kDeviceStateIdle && !app.IsMicrophoneStandby()) {
        PublishStopState("当前任务已结束，机器人已恢复待命，可以使用唤醒词叫醒。");
    } else {
        PublishStopState("当前任务已结束；机器人仍在启动或切换状态，请稍后再试。");
    }
}

void TextChatServer::PublishAudioState(const char* error) {
    AudioCodec* codec = Board::GetInstance().GetAudioCodec();
    const int volume = codec == nullptr ? 0 : codec->output_volume();
    if (codec != nullptr && volume > 0) {
        unmuted_volume_ = volume;
    }

    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return;
    }
    cJSON_AddStringToObject(root, "type", "audio_state");
    cJSON_AddBoolToObject(root, "muted", codec != nullptr && volume == 0);
    cJSON_AddNumberToObject(root, "volume", volume);
    if (error != nullptr) {
        cJSON_AddStringToObject(root, "error", error);
    }
    char* json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == nullptr) {
        return;
    }

    QueueBroadcast(json);
}

void TextChatServer::PublishMicrophoneState(const char* error) {
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return;
    }
    cJSON_AddStringToObject(root, "type", "microphone_state");
    cJSON_AddBoolToObject(root, "standby", Application::GetInstance().IsMicrophoneStandby());
    if (error != nullptr) {
        cJSON_AddStringToObject(root, "error", error);
    }
    char* json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == nullptr) {
        return;
    }

    QueueBroadcast(json);
}

void TextChatServer::PublishStopState(const char* message) {
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return;
    }
    cJSON_AddStringToObject(root, "type", "stop_state");
    cJSON_AddBoolToObject(root, "working", stop_in_progress_.load());
    if (message != nullptr) {
        cJSON_AddStringToObject(root, "message", message);
    }
    char* json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == nullptr) {
        return;
    }

    QueueBroadcast(json);
}

void TextChatServer::PublishWakeWordState(const char* error) {
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return;
    }
    cJSON_AddStringToObject(root, "type", "wake_word_state");
    cJSON_AddStringToObject(root, "mode", WakeWordSettings::GetInstance().GetModeName());
    if (error != nullptr) {
        cJSON_AddStringToObject(root, "error", error);
    }
    char* json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == nullptr) {
        return;
    }

    QueueBroadcast(json);
}
