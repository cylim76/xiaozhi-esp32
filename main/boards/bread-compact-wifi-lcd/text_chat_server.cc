#include "text_chat_server.h"
#ifdef CONFIG_BILINGUAL_WAKE_WORD
#include "korean_wake_setup.h"
#endif

#include "application.h"
#include "audio/wake_word_settings.h"
#include "audio_codec.h"
#include "board.h"
#include "display/display.h"
#include "light_gateway_controller.h"
#include "robot_lcd_display.h"

#include <esp_log.h>
#include <cJSON.h>
#include <wifi_manager.h>

#if LV_USE_QRCODE
// main/CMakeLists.txt namespaces the LVGL copy to avoid esp_emote_gfx collisions.
#define qrcodegen_encodeText lvgl_qrcodegen_encodeText
#define qrcodegen_getModule lvgl_qrcodegen_getModule
#include <src/libs/qrcode/qrcodegen.h>
#undef qrcodegen_getModule
#undef qrcodegen_encodeText
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace {

// Fixed QR version 2 fits the complete HTTP URL of an IPv4 LAN address.
// Generate only on IP change. No address or credentials go to a third-party QR service.
std::string BuildWebQr(const std::string& ip) {
#if LV_USE_QRCODE
    if (ip.empty())
        return {};
    uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(2)], qr[sizeof(temp)];
    const auto url = "http://" + ip + "/";
    if (lvgl_qrcodegen_encodeText(url.c_str(), temp, qr, qrcodegen_Ecc_MEDIUM, 2, 2,
                                  qrcodegen_Mask_AUTO, false)) {
        std::string cells(25 * 25, '0');
        for (int i = 0; i < 625; ++i)
            if (lvgl_qrcodegen_getModule(qr, i % 25, i / 25))
                cells[i] = '1';
        return cells;
    }
#endif
    return {};
}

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
    #displayPanel{min-width:0;grid-template-columns:minmax(0,1fr)}
    #panelTools{min-width:0;grid-template-columns:minmax(0,1fr)}
    #panelPad{--ink:#164740;--key:#e4f0ed;--on:#bbdfd3;--stop:#fce1d6;--hot:#ab3222;padding:9px;background:#f9faf4;color:var(--ink);border-radius:14px;display:grid;gap:7px}
    #panelPad.night{--ink:#91f6a6;--key:#0c2519;--on:#1c5335;--stop:#321c14;--hot:#ffb18b;background:#030b08}
    #panelPad button{min-height:44px;padding:0;background:var(--key);color:var(--ink);font-size:21px;display:grid;place-items:center;touch-action:manipulation}
    #panelPad button:active{filter:brightness(.85)}
    #panelPad button[aria-pressed=true]{background:var(--on);box-shadow:inset 0 0 0 1px currentColor}
    #panelPad #quickStop{color:var(--hot);background:var(--stop)}
    #panelPad svg{width:23px;height:23px;stroke:currentColor;fill:none;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
    #panelPad #quickNight[aria-pressed=true] svg{fill:currentColor}
    #panelPad .strike{display:none}
    #panelPad [aria-pressed=true] .strike,#panelPad .silent .strike{display:block;stroke-width:3}
    .pad-top,.pad-row{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:7px}
    .pad-row output{grid-column:span 2;display:flex;justify-content:center;align-items:center;gap:8px;font-size:18px;font-variant-numeric:tabular-nums}
    .panel-actions:not([hidden]){display:flex;align-items:center;gap:6px;flex-wrap:wrap}
    .panel-actions button{min-height:38px}
    #quickInfo{white-space:pre-wrap;overflow-wrap:anywhere;padding:8px 0;font-size:14px}
    #panelTools summary{font-size:14px;padding:5px 0;cursor:pointer}
  </style>
</head>
<body><main class="app"><header><h1>AI机器人</h1><div class="header-tools"><span id="state" class="state">连接中</span><button id="stopAll" class="secondary icon-button stop-button" type="button" title="结束当前任务并恢复待命" aria-label="结束当前任务并恢复待命" disabled>⏹</button><button id="standbyToggle" class="secondary icon-button" type="button" title="进入待机" aria-label="进入待机" aria-pressed="false" disabled>🎙</button><button id="muteToggle" class="secondary icon-button" type="button" title="静音" aria-label="静音" aria-pressed="false" disabled>🔊</button><button id="gatewayToggle" aria-controls="gateway" aria-expanded="false" class="secondary icon-button" type="button" title="设置" aria-label="设置">⚙</button></div></header>
<section id="gateway" class="gateway" hidden>
  <div class="settings-tabs" role="tablist" aria-label="设置">
    <button id="volumeTab" class="secondary" type="button" role="tab" aria-controls="volumePanel" aria-selected="true">音量</button>
    <button id="wakeTab" class="secondary" type="button" role="tab" aria-controls="wakePanel" aria-selected="false" tabindex="-1">唤醒</button>
    <button id="displayTab" class="secondary" type="button" role="tab" aria-controls="displayPanel" aria-selected="false" tabindex="-1">显示</button>
    <button id="zigbeeTab" class="secondary" type="button" role="tab" aria-controls="zigbeePanel" aria-selected="false" tabindex="-1">Zigbee 网关</button>
  </div>
  <div id="volumePanel" class="gateway-grid" role="tabpanel" aria-labelledby="volumeTab"><div class="volume-row"><input id="volumeSlider" type="range" min="0" max="100" step="1" value="70" aria-label="扬声器音量" disabled><span id="volumeValue" class="volume-value">70%</span></div><div class="hint">0% 等同静音；调到大于 0% 会自动解除静音。</div>
  </div>
  <div id="displayPanel" class="gateway-grid" role="tabpanel" aria-labelledby="displayTab" hidden>
    <div id="panelTools" class="gateway-grid" hidden>
      <svg width="0" height="0" aria-hidden="true" style="position:absolute">
        <defs>
          <symbol id="micGlyph" viewBox="0 0 24 24"><rect x="9" y="2" width="6" height="13" rx="3"/><path d="M5 10v2a7 7 0 0 0 14 0v-2M12 19v3M9 22h6"/></symbol>
          <symbol id="speakerGlyph" viewBox="0 0 24 24"><path d="M3 9h4l6-5v16l-6-5H3z M16 8q4 4 0 8 M19 5q7 7 0 14"/></symbol>
          <symbol id="sunGlyph" viewBox="0 0 24 24"><circle cx="12" cy="12" r="4"/><path d="M12 1v3m0 16v3M1 12h3m16 0h3M4 4l2 2m12 12 2 2M4 20l2-2M18 6l2-2"/></symbol>
        </defs>
      </svg>
      <div id="panelPad">
        <div class="pad-top">
          <button id="quickStop" type="button" aria-label="停止本轮" title="停止本轮"><svg viewBox="0 0 24 24"><rect x="5" y="5" width="14" height="14" rx="2" fill="currentColor"/></svg></button>
          <button id="quickMic" type="button" aria-label="麦克风静音" aria-pressed="false" title="麦克风静音"><svg viewBox="0 0 24 24"><use href="#micGlyph"/><path class="strike" d="M2 2L22 22"/></svg></button>
          <button id="quickMute" type="button" aria-label="喇叭静音" aria-pressed="false" title="喇叭静音"><svg viewBox="0 0 24 24"><use href="#speakerGlyph"/><path class="strike" d="M2 2L22 22"/></svg></button>
          <button id="quickNight" type="button" aria-label="夜间模式" aria-pressed="false" title="夜间模式"><svg viewBox="0 0 24 24"><path d="M21 14A9.4 9.4 0 0 1 10 3a9.4 9.4 0 1 0 11 11Z"/></svg></button>
        </div>
        <div class="pad-row" role="group" aria-label="音量">
          <button type="button" data-action="vol_down" aria-label="音量减">−</button>
          <output id="quickAudio"><svg viewBox="0 0 24 24"><use href="#speakerGlyph"/><path class="strike" d="M2 2L22 22"/></svg><b id="quickVolume"></b></output>
          <button type="button" data-action="vol_up" aria-label="音量加">＋</button>
        </div>
        <div class="pad-row" role="group" aria-label="亮度">
          <button type="button" data-action="dim" aria-label="亮度减">−</button>
          <output><svg viewBox="0 0 24 24"><use href="#sunGlyph"/></svg><b id="quickBrightness"></b></output>
          <button type="button" data-action="brighten" aria-label="亮度加">＋</button>
        </div>
      </div>
      <label class="check"><input type="checkbox" id="automaticNight">自动夜间模式（22:00 至次日 07:00）</label>
      <span id="nightHint" class="hint"></span>
      <div class="panel-actions">
        <button type="button" id="quickSleep" class="secondary">息屏</button>
        <button type="button" data-action="talk" class="secondary">唤醒对话</button>
        <button type="button" id="quickNetwork" class="secondary">显示网络信息</button>
      </div>
      <div id="quickPages" class="panel-actions" hidden>
        <button type="button" data-action="previous" class="secondary">上一页</button>
        <span id="quickPage"></span>
        <button type="button" data-action="next" class="secondary">下一页</button>
      </div>
      <details><summary>网络和触控信息</summary>
        <div id="quickInfo"></div>
        <canvas id="quickQr" width="165" height="165" role="img" aria-label="本机网页二维码" hidden></canvas>
      </details>
      <span id="quickResult" class="hint" role="status"></span>
    </div>
    <label for="displayAngle">屏幕旋转角度（顺时针）</label>
    <select id="displayAngle" disabled>
      <option value="0">0°（默认）</option>
      <option value="90">90°</option>
      <option value="180">180°</option>
      <option value="270">270°</option>
    </select>
    <div class="gateway-actions"><button id="displaySave" type="button" disabled>保存</button></div>
    <span id="displayResult" class="hint" role="status"></span>
  </div>
  <div id="wakePanel" class="gateway-grid" role="tabpanel" aria-labelledby="wakeTab" hidden>
    <div id="legacyWakeSettings" hidden>
      <label>启用的离线唤醒词<select id="wakeWordMode"><option value="both">你好小智 / Hi ESP</option><option value="chinese">仅你好小智</option><option value="english">仅 Hi ESP</option></select></label>
      <button id="wakeWordSave" type="button">保存唤醒词</button>
    </div>
    <div id="customWakeSettings" hidden>
      <div id="wakeLanguageSettings" hidden>
        <div class="gateway-actions">
          <label class="check"><input id="enableChineseWake" type="checkbox" checked>中文唤醒</label>
          <label class="check"><input id="enableKoreanWake" type="checkbox">韩语唤醒</label>
          <button id="saveWakeLanguage" type="button" disabled>保存</button>
        </div>
      </div>
      <div id="chineseWakeSettings">
        <div class="gateway-actions"><label>中文<select id="wakeSetupMode"><option value="default">默认</option><option value="custom">自定义</option></select></label><span id="currentChineseWake"></span></div>
        <button id="useDefaultWake" type="button">使用默认唤醒词</button>
        <div id="customWakeForm" hidden>
        <button id="useSavedWake" type="button" hidden>使用已保存的自定义词</button>
        <label>自定义短语<input id="customWakeWord" maxlength="8" placeholder="例如 小智管家"></label>
        <label>拼音（多音字可修正）<input id="customWakePinyin" maxlength="63" autocomplete="off"></label>
        <button id="startWakeTrial" type="button">开始试说</button>
        <div id="wakeTrial" hidden>
          <p class="hint">每次点「试说」后，在 5 秒内对机器人说一次。三次完成后确认保存。</p>
          <ol id="wakeAttempts" aria-live="polite"><li>待测试</li><li>待测试</li><li>待测试</li></ol>
          <div class="gateway-actions">
            <button id="listenWakeTrial" type="button">试说</button>
            <button id="saveWakeTrial" type="button" disabled>保存自定义词</button>
            <button id="cancelWakeTrial" class="secondary" type="button">取消</button>
          </div>
        </div>
      </div>
      </div>
      <div id="koreanWakeSettings" hidden>
        <div class="gateway-actions"><label>韩语<select id="koreanWakeMode"><option value="default">默认</option><option value="custom">自定义</option></select></label><span id="currentKoreanWake">오픈클로</span></div>
        <button id="useDefaultKorean" type="button" hidden>使用默认词</button>
        <div id="customKoreanForm" class="gateway-grid" hidden>
          <label>韩语唤醒词<input id="koreanWakePhrase" maxlength="9" placeholder="보리" lang="ko" autocomplete="off"></label>
          <div class="gateway-actions">
            <button id="generateKoreanWake" type="button">生成模型</button>
            <button id="cancelKoreanGeneration" type="button" hidden>取消生成</button>
            <button id="previewKoreanWake" type="button" hidden>试听</button>
            <button id="calibrateKoreanWake" type="button">本地录三遍</button>
            <button id="cancelKoreanCalibration" type="button" hidden>取消校准</button>
            <button id="tryKoreanWake" type="button" hidden>试说</button>
            <button id="saveKoreanWake" type="button" hidden>保存使用</button>
          </div>
          <details id="koreanPairPanel"><summary id="koreanPairState">模型服务 · 未配对</summary>
            <label>服务地址<input id="koreanApiUrl" maxlength="169" placeholder="https://"></label>
            <label>配对码<input id="koreanPairCode" type="password" inputmode="numeric" maxlength="8" autocomplete="off"></label>
            <button id="pairKoreanWake" type="button">配对</button>
          </details>
          <div id="koreanWakeResult" role="status" aria-live="polite"></div>
        </div>
      </div>
    </div>
    <div id="wakeWordResult" class="gateway-result" role="status">正在读取唤醒词设置…</div>
  </div>
  <div id="zigbeePanel" class="gateway-grid" role="tabpanel" aria-labelledby="zigbeeTab" hidden><label>网关地址<input id="gatewayUrl" maxlength="96" value="http://192.168.1.195"></label><label>局域网 API 密钥<input id="gatewayToken" type="password" maxlength="64" autocomplete="new-password" placeholder="已配置时留空表示保留原密钥"></label><label>配置验证码（长按小智 BOOT 键，在屏幕上查看，60 秒内有效）<input id="gatewayCode" type="password" maxlength="8" autocomplete="off"></label><label class="check"><input id="gatewayClear" type="checkbox">清除已保存的密钥</label><div class="gateway-actions"><button id="gatewaySave" type="button">保存网关</button><button id="gatewayTest" class="secondary" type="button">测试/读取状态</button></div><div id="gatewayResult" class="gateway-result">正在读取配置…</div>
  </div>
</section>
<section id="messages"><div class="msg system">此页面直接使用机器人当前绑定的小智智能体。</div></section><form id="form"><textarea id="input" maxlength="1024" placeholder="输入消息，Enter 发送，Shift+Enter 换行"></textarea><button id="send" disabled>发送</button></form></main>
<script src="/wake-pinyin.js"></script>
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
    quick('quickStop').disabled=stopButton.disabled;
    stopButton.classList.toggle('working',working);
    stopButton.textContent=working?'…':'⏹';
    stopButton.title=working?'正在结束当前任务…':'结束当前任务并恢复待命';
    stopButton.setAttribute('aria-label',stopButton.title);
}
function receiveMessage(message){
    if(message.type==='panel_state'){renderPanel(message);return;}
    if(message.type==='display_state'){
        renderPanel(message);
        clearTimeout(displayTimer);
        displaySupported=message.supported===true;
        displayAngle.disabled=displaySave.disabled=!displaySupported;
        if(displaySupported)displayAngle.value=String(message.degrees);
        displayResult.textContent=message.error ? '设置失败：'+message.error
            : !displaySupported ? '当前屏幕配置不支持旋转'
            : (message.saved ? '已保存 ' : '当前角度 ') + message.degrees+'°';
        return;
    }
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
        renderMic();
        return;
    }
    if(message.type==='wake_setup'){
        showWakeSetup(message);
        return;
    }
    if(message.type==='wake_word_state'){
        if(!document.querySelector('#customWakeSettings').hidden)return;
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
        renderAudio();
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
    ws.onopen=()=>{state.textContent='已连接';state.classList.add('online');state.classList.remove('offline');button.disabled=false;ws.send(JSON.stringify({type:'audio_state'}));ws.send(JSON.stringify({type:'microphone_state'}));ws.send(JSON.stringify({type:'wake_word_state'}));sendWakeSetup('status');ws.send(JSON.stringify({type:'stop_state'}))};
    ws.onclose=()=>{stopWakePolling();assistantReply=null;state.textContent='已断网';state.classList.remove('online');state.classList.add('offline');button.disabled=true;stopButton.disabled=true;standbyButton.disabled=true;muteButton.disabled=true;volumeSlider.disabled=true;setTimeout(connect,1500)};
    ws.addEventListener('open',()=>{
        if(displayTab.getAttribute('aria-selected')==='true')requestDisplayState();
    });
    ws.addEventListener('close',()=>{
        clearTimeout(displayTimer);
        displaySupported=false;
        clearTimeout(panelTimer);panelState=null;panelTools.hidden=true;
        displayAngle.disabled=displaySave.disabled=true;
        displayResult.textContent='连接断开，正在重连';
    });
    ws.onerror=()=>ws.close();
    ws.onmessage=e=>{try{receiveMessage(JSON.parse(e.data))}catch{}};
}
async function gatewayApi(path,options){const r=await fetch(path,options),text=await r.text();let data;try{data=JSON.parse(text)}catch{data={error:text||`HTTP ${r.status}`}}if(!r.ok||data.ok===false)throw new Error(data.error||data.message||`HTTP ${r.status}`);return data}
async function loadGateway(){try{const x=await gatewayApi('/api/gateway/config');document.querySelector('#gatewayUrl').value=x.base_url;gatewayResult.textContent=x.token_configured?'API 密钥已配置（不会回显）':'尚未配置 API 密钥'}catch(e){gatewayResult.textContent='读取失败：'+e.message}}
const quick=id=>document.getElementById(id);
const panelTools=quick('panelTools');
const stepKey=action=>panelTools.querySelector('[data-action="'+action+'"]');
let panelState=null, lastQr='', panelTimer;
function renderAudio(){
    const v=Number(volumeSlider.value);
    quick('quickVolume').textContent=v+'%';
    quick('quickAudio').classList.toggle('silent',audioMuted);
    quick('quickMute').setAttribute('aria-pressed',String(audioMuted));
    stepKey('vol_down').disabled=v===0;
    stepKey('vol_up').disabled=v===100;
}
function renderMic(){
    quick('quickMic').setAttribute('aria-pressed',String(microphoneStandby));
    stepKey('talk').disabled=microphoneStandby||!panelState?.idle;
}
function renderPanel(m){
    if(!m.panel){panelTools.hidden=true;return;}
    clearTimeout(panelTimer);
    panelTools.hidden=false;
    panelState=m;
    quick('quickResult').textContent=m.error||'';
    if(Number.isInteger(m.volume)){
        receiveMessage({type:'audio_state',volume:m.volume,muted:m.volume===0});
    }
    receiveMessage({type:'microphone_state',standby:m.mic_muted});
    quick('panelPad').classList.toggle('night',m.night);
    quick('quickNight').setAttribute('aria-pressed',String(m.night));
    quick('automaticNight').checked=m.automatic;
    quick('nightHint').textContent=m.automatic&&!m.clock_valid?'等待机器人校时':(m.night?'夜间模式':'日间模式')+' · 点月亮切换并关闭自动模式';
    quick('quickBrightness').textContent=m.brightness+'%';
    stepKey('dim').disabled=m.brightness<=10;
    stepKey('brighten').disabled=m.brightness>=100;
    quick('quickSleep').textContent=m.asleep?'点亮屏幕':'息屏';
    quick('quickNetwork').textContent=m.network?'返回主屏':'显示网络信息';
    quick('quickPages').hidden=m.pages<=1;
    quick('quickPage').textContent=m.page+' / '+m.pages;
    stepKey('previous').disabled=m.page<=1;
    stepKey('next').disabled=m.page>=m.pages;
    quick('quickInfo').textContent='Wi-Fi  '+(m.ssid||'未连接')+'\nIP  '+(m.ip||'—')+'\n触控  '+(m.touch||'未检测到兼容控制器');
    const qr=quick('quickQr');
    if(m.qr!==lastQr){
        lastQr=m.qr;
        qr.hidden=!/^[01]{625}$/.test(m.qr);
        if(!qr.hidden){
            const ctx=qr.getContext('2d');
            ctx.fillStyle='#fff';ctx.fillRect(0,0,165,165);ctx.fillStyle='#000';
            for(let i=0;i<625;i++)if(m.qr[i]==='1')ctx.fillRect((4+i%25)*5,(4+Math.floor(i/25))*5,5,5);
        }
    }
}
function sendPanel(action,value){
    if(!panelState||ws?.readyState!==1)return;
    ws.send(JSON.stringify({type:'panel_control',action,value}));
    clearTimeout(panelTimer);
    panelTimer=setTimeout(()=>{quick('quickResult').textContent='等待同步';requestDisplayState()},3500);
}
panelTools.querySelectorAll('[data-action]').forEach(key=>key.onclick=()=>sendPanel(key.dataset.action));
quick('quickStop').onclick=()=>stopButton.click();
quick('quickMic').onclick=()=>standbyButton.click();
quick('quickMute').onclick=()=>muteButton.click();
quick('quickNight').onclick=()=>sendPanel('night',!panelState.night);
quick('automaticNight').onchange=e=>sendPanel('automatic',e.target.checked);
quick('quickSleep').onclick=()=>sendPanel(panelState.asleep?'wake':'sleep');
quick('quickNetwork').onclick=()=>sendPanel('network',!panelState.network);
const displayTab=document.querySelector('#displayTab');
const displayAngle=document.querySelector('#displayAngle');
const displaySave=document.querySelector('#displaySave');
const displayResult=document.querySelector('#displayResult');
let displaySupported=false;
let displayTimer;
function sendDisplayRequest(request, status){
    if(!ws||ws.readyState!==1)return;
    displayAngle.disabled=displaySave.disabled=true;
    displayResult.textContent=status;
    ws.send(JSON.stringify(request));
    clearTimeout(displayTimer);
    displayTimer=setTimeout(()=>{
        displayAngle.disabled=displaySave.disabled=!displaySupported;
        displayResult.textContent='未收到屏幕设置结果，请重新进入显示页签查询';
    },6000);
}
function requestDisplayState(){
    sendDisplayRequest({type:'display_state'},'读取屏幕设置…');
}
displaySave.onclick=()=>{
    sendDisplayRequest({type:'set_display_rotation',degrees:Number(displayAngle.value)},'保存中…');
};
const settingsToggle = document.querySelector('#gatewayToggle');
const settingsTabs = Array.from(gateway.querySelectorAll('[role="tab"]'));
function selectSettingsTab(selectedTab) {
    for (const tab of settingsTabs) {
        const selected = tab === selectedTab;
        tab.setAttribute('aria-selected', String(selected));
        tab.tabIndex = selected ? 0 : -1;
        document.getElementById(tab.getAttribute('aria-controls')).hidden = !selected;
    }
    if (selectedTab.id === 'wakeTab') sendWakeSetup('status');
    if (selectedTab === displayTab) requestDisplayState();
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
    if (!gateway.hidden) {
        loadGateway();
        sendWakeSetup('status');
        if (displayTab.getAttribute('aria-selected') === 'true') requestDisplayState();
    }
};
const wakeMode = document.querySelector('#wakeSetupMode');
const chineseWakeToggle = document.querySelector('#enableChineseWake');
const koreanWakeToggle = document.querySelector('#enableKoreanWake');
const saveWakeLanguage = document.querySelector('#saveWakeLanguage');
const wakeInput = document.querySelector('#customWakeWord');
const wakePinyin = document.querySelector('#customWakePinyin');
const wakeForm = document.querySelector('#customWakeForm');
const wakeTrial = document.querySelector('#wakeTrial');
const listenWake = document.querySelector('#listenWakeTrial');
const saveWake = document.querySelector('#saveWakeTrial');
const attempts = Array.from(document.querySelectorAll('#wakeAttempts li'));
let ownedTrial = 0;
let wakePolling = 0;
let appliedWakeLanguage = 'chinese';
let languageDirty = false;
let languageLocked = false;
function sendWakeSetup(action, fields = {}) {
    if (ws && ws.readyState === 1) {
        ws.send(JSON.stringify({type:'wake_setup', action, trial:ownedTrial, ...fields}));
    } else if (action !== 'status') {
        wakeWordResult.textContent = '请等待机器人重新连接网页。';
    }
}
function stopWakePolling() {
    clearInterval(wakePolling);
    wakePolling = 0;
}
function setWakeMode() {
    const custom = wakeMode.value === 'custom';
    document.querySelector('#chineseWakeSettings').hidden = !chineseWakeToggle.checked;
    document.querySelector('#koreanWakeSettings').hidden = !koreanWakeToggle.checked ||
        document.querySelector('#wakeLanguageSettings').hidden;
    wakeForm.hidden = !custom;
    document.querySelector('#useDefaultWake').hidden = custom;
}
function selectedLanguage() {
    if (chineseWakeToggle.checked && koreanWakeToggle.checked) return 'bilingual';
    if (chineseWakeToggle.checked) return 'chinese';
    return koreanWakeToggle.checked ? 'korean' : '';
}
function updateLanguageForm() {
    const mode = selectedLanguage();
    saveWakeLanguage.disabled = languageLocked || !mode || mode === appliedWakeLanguage;
    if (!mode) wakeWordResult.textContent = '请至少选一种唤醒语言。';
    setWakeMode();
}
function showWakeSetup(message) {
    document.querySelector('#customWakeSettings').hidden = !message.available;
    document.querySelector('#legacyWakeSettings').hidden = message.available;
    if (!message.available) {
        if (message.error) wakeWordResult.textContent = message.error;
        return;
    }
    document.querySelector('#wakeLanguageSettings').hidden = !message.korean_available;
    appliedWakeLanguage = message.language_mode || 'chinese';
    languageLocked = Boolean(message.trial);
    if (!languageDirty || message.action === 'language') {
        chineseWakeToggle.checked = appliedWakeLanguage !== 'korean';
        koreanWakeToggle.checked = appliedWakeLanguage !== 'chinese';
        languageDirty = false;
    }
    chineseWakeToggle.disabled = languageLocked;
    koreanWakeToggle.disabled = languageLocked || !message.korean_available;
    const koreanWord = message.korean_word || '오픈클로';
    document.querySelector('#currentKoreanWake').textContent = koreanWord;
    document.querySelector('#currentChineseWake').textContent = message.custom_enabled && message.saved_word ?
        message.saved_word : '你好小智 / Hi ESP';
    if (!koreanWakeMode.dataset.initialized) {
        koreanWakeMode.value = koreanWord === '오픈클로' ? 'default' : 'custom';
        koreanWakeMode.dataset.initialized = 'true';
        refreshKoreanForm();
    }
    document.querySelector('#useDefaultKorean').hidden = koreanWord === '오픈클로' || koreanWakeMode.value !== 'default';
    if (message.action === 'start' && message.trial && !message.error) {
        ownedTrial = message.trial;
        stopWakePolling();
    }
    if (!message.trial || message.trial !== ownedTrial) {
        ownedTrial = 0;
        stopWakePolling();
    } else if (!wakePolling) {
        wakePolling = setInterval(() => sendWakeSetup('status'), 400);
    }
    if (message.action === 'default' || message.action === 'custom' || message.action === 'save' || !wakeMode.dataset.initialized) {
        wakeMode.value = message.custom_enabled || ownedTrial ? 'custom' : 'default';
        wakeMode.dataset.initialized = 'true';
    }
    if (!wakeInput.value && !ownedTrial && message.saved_word) {
        wakeInput.value = message.saved_word;
        wakePinyin.value = message.saved_pinyin;
    }
    updateLanguageForm();
    wakeTrial.hidden = !ownedTrial;
    document.querySelector('#useSavedWake').hidden = !message.saved_word || message.custom_enabled || Boolean(ownedTrial);
    wakeInput.readOnly = wakePinyin.readOnly = Boolean(ownedTrial);
    document.querySelector('#startWakeTrial').disabled = Boolean(ownedTrial);
    if (ownedTrial) {
        const results = message.results;
        const next = results.indexOf(0);
        results.forEach((value, i) => {
            attempts[i].textContent = value === 1 ? '识别成功' : value === -1 ? '未识别到' :
                message.listening && i === next ? '请说唤醒词…' : '待测试';
        });
        listenWake.disabled = message.listening || next < 0;
        listenWake.textContent = next < 0 ? '试说完成' : '试说第 ' + (next + 1) + ' 次';
        saveWake.disabled = next >= 0 || !results.includes(1);
    }
    if (selectedLanguage() && (message.error || message.action !== 'status' || !ownedTrial)) {
        const words = Array.isArray(message.active_words) ? message.active_words : [];
        wakeWordResult.textContent = message.error ||
            (words.length ? '当前唤醒词：' + words.join(' / ') : '没有可用的唤醒词');
    }
}
wakeMode.onchange = () => {
    if (wakeMode.value === 'default' && ownedTrial) sendWakeSetup('cancel');
    setWakeMode();
};
chineseWakeToggle.onchange = koreanWakeToggle.onchange = () => {
    languageDirty = selectedLanguage() !== appliedWakeLanguage;
    updateLanguageForm();
    if (!languageDirty) sendWakeSetup('status');
};
saveWakeLanguage.onclick = () => {
    const language = selectedLanguage();
    if (language) sendWakeSetup('language', {word: language});
};
const koreanWakeMode = document.querySelector('#koreanWakeMode');
const koreanPhrase = document.querySelector('#koreanWakePhrase');
const koreanResult = document.querySelector('#koreanWakeResult');
const koreanPanel = document.querySelector('#koreanPairPanel');
const koreanPairCode = document.querySelector('#koreanPairCode');
const koreanApiUrl = document.querySelector('#koreanApiUrl');
const koreanForm = document.querySelector('#customKoreanForm');
const generateKorean = document.querySelector('#generateKoreanWake');
const cancelKoreanGeneration = document.querySelector('#cancelKoreanGeneration');
const previewKorean = document.querySelector('#previewKoreanWake');
const calibrateKorean = document.querySelector('#calibrateKoreanWake');
const cancelKoreanCalibration = document.querySelector('#cancelKoreanCalibration');
const tryKorean = document.querySelector('#tryKoreanWake');
const saveKorean = document.querySelector('#saveKoreanWake');
const pairKorean = document.querySelector('#pairKoreanWake');
const defaultKorean = document.querySelector('#useDefaultKorean');
let koreanPoll = 0;
let koreanRequestVersion = 0;
let koreanPaired = false;
let koreanModelPhrase = '';
let koreanPreview = {};
const koreanPreviewAudio = new Audio();

function disableKoreanActions(disabled) {
    for (const button of [generateKorean, cancelKoreanGeneration, pairKorean, previewKorean, calibrateKorean,
                          cancelKoreanCalibration, tryKorean, saveKorean]) {
        button.disabled = disabled;
    }
}

async function koreanWakeApi(action, fields = {}) {
    const version = ++koreanRequestVersion;
    clearTimeout(koreanPoll);
    if (action) {
        koreanPreviewAudio.pause();
        window.speechSynthesis?.cancel();
        disableKoreanActions(true);
    }
    try {
        const response = await fetch('/api/wake/korean', action ? {
            method: 'POST',
            headers: {'Content-Type': 'application/json', 'X-Xiaozhi-Wake': '1'},
            body: JSON.stringify({action, ...fields})
        } : {cache: 'no-store'});
        const state = await response.json();
        if (version !== koreanRequestVersion) return;
        if (!response.ok) throw new Error(state.error || '操作失败');
        koreanPaired = state.paired;
        document.querySelector('#koreanPairState').textContent = koreanPaired ? '模型服务 · 已配对' : '模型服务 · 未配对';
        if (!koreanApiUrl.value) koreanApiUrl.value = state.url || '';
        if (state.phrase) {
            const inputPhrase = exactKoreanPhrase();
            if (!inputPhrase || (state.has_draft && inputPhrase === koreanModelPhrase)) {
                koreanPhrase.value = state.phrase;
            }
            if (state.has_draft) koreanModelPhrase = state.phrase;
        }
        const busy = ['busy', 'listening', 'recording'].includes(state.state);
        const ready = ['ready', 'timeout', 'matched'].includes(state.state);
        disableKoreanActions(busy);
        cancelKoreanGeneration.hidden = !state.generating;
        cancelKoreanGeneration.disabled = !state.generating;
        previewKorean.hidden = tryKorean.hidden = !ready;
        cancelKoreanCalibration.hidden = !['calibration_step', 'calibration_retry'].includes(state.state);
        koreanPreview = { phrase: state.phrase, audio: state.preview };
        calibrateKorean.textContent = state.recorded > 0 && state.recorded < 3
            ? `录第 ${state.recorded + 1}/3 遍` : state.state === 'calibration_retry' ? '重录三遍' : '本地录三遍';
        tryKorean.textContent = state.calibrated ? '试说校准词' : '试说';
        saveKorean.hidden = state.state !== 'matched';
        const phrase = state.has_draft && state.phrase ? '「' + state.phrase + '」 ' : '';
        koreanResult.textContent = phrase + state.message;
        if (busy) koreanPoll = setTimeout(() => koreanWakeApi(), 650);
        if (action === 'save' || action === 'default') sendWakeSetup('status');
        if (koreanPaired && state.state === 'idle') koreanPanel.open = false;
    } catch (error) {
        if (version !== koreanRequestVersion) return;
        koreanResult.textContent = error.message;
        disableKoreanActions(false);
    }
}
function refreshKoreanForm() {
    const custom = koreanWakeMode.value === 'custom';
    koreanForm.hidden = !custom;
    defaultKorean.hidden = custom || document.querySelector('#currentKoreanWake').textContent === '오픈클로';
    if (custom) koreanWakeApi();
}
koreanWakeMode.onchange = refreshKoreanForm;
const exactKoreanPhrase = () => koreanPhrase.value.trim().normalize('NFC');
pairKorean.onclick = () => {
    const code = koreanPairCode.value.trim();
    koreanPairCode.value = '';
    koreanWakeApi('pair', {url: koreanApiUrl.value.trim(), code});
};
generateKorean.onclick = () => {
    if (!koreanPaired) {
        koreanPanel.open = true;
        koreanResult.textContent = '请先配对模型服务。';
        return;
    }
    koreanWakeApi('generate', {phrase: exactKoreanPhrase()});
};
cancelKoreanGeneration.onclick = () => koreanWakeApi('cancel_generate');
tryKorean.onclick = () => koreanWakeApi('listen');
calibrateKorean.onclick = () => koreanWakeApi('calibrate', {phrase: exactKoreanPhrase()});
cancelKoreanCalibration.onclick = () => koreanWakeApi('cancel_calibration');
saveKorean.onclick = () => koreanWakeApi('save');
defaultKorean.onclick = () => koreanWakeApi('default');
previewKorean.onclick = () => {
    if (koreanPreview.audio) {
        koreanPreviewAudio.src = '/api/wake/korean/preview';
        koreanPreviewAudio.play().catch(() => { koreanResult.textContent = '试听播放失败，请重试。'; });
        return;
    }
    const speech = window.speechSynthesis;
    const voice = speech?.getVoices().find(voice => /^ko(?:[-_]|$)/i.test(voice.lang));
    if (!voice || !koreanPreview.phrase) {
        koreanResult.textContent = '试听音频暂不可用，可以继续试说或校准。';
        return;
    }
    const utterance = new SpeechSynthesisUtterance(koreanPreview.phrase);
    utterance.voice = voice;
    utterance.lang = voice.lang;
    speech.cancel();
    speech.speak(utterance);
};
wakeInput.oninput = () => {
    const value = wakeInput.value.trim();
    if (window.pinyinPro && /^[\u4e00-\u9fff]{2,8}$/.test(value)) {
        wakePinyin.value = window.pinyinPro.pinyin(value, {toneType:'none', v:true});
    } else {
        wakePinyin.value = '';
    }
};
document.querySelector('#useSavedWake').onclick = () => sendWakeSetup('custom');
document.querySelector('#useDefaultWake').onclick = () => sendWakeSetup('default');
document.querySelector('#startWakeTrial').onclick = () => sendWakeSetup('start', {
    word:wakeInput.value.trim(), pinyin:wakePinyin.value.toLowerCase().trim().replace(/\s+/g, ' ')
});
document.querySelector('#cancelWakeTrial').onclick = () => sendWakeSetup('cancel');
listenWake.onclick = () => {listenWake.disabled=true;sendWakeSetup('listen');};
saveWake.onclick = () => {saveWake.disabled=true;sendWakeSetup('save');};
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

#ifdef CONFIG_KOREAN_WEB_WAKE_TEST
esp_err_t KoreanWakeTestHandler(httpd_req_t* req) {
    extern const unsigned char start[] asm("_binary_ko_wake_test_html_start");
    extern const unsigned char end[] asm("_binary_ko_wake_test_html_end");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, reinterpret_cast<const char*>(start), end - start);
}
#endif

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

esp_err_t TextChatServer::WakePinyinHandler(httpd_req_t* req) {
    extern const unsigned char start[] asm("_binary_wake_pinyin_js_start");
    extern const unsigned char end[] asm("_binary_wake_pinyin_js_end");
    httpd_resp_set_type(req, "application/javascript; charset=utf-8");
    return httpd_resp_send(req, reinterpret_cast<const char*>(start), end - start);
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

    if (strcmp(type->valuestring, "display_state") == 0) {
        cJSON_Delete(root);
        Application::GetInstance().Schedule([]() { GetInstance().PublishDisplayState(); });
        return ESP_OK;
    }

    if (strcmp(type->valuestring, "panel_control") == 0) {
        const auto* field = cJSON_GetObjectItemCaseSensitive(root, "action");
        const auto* param = cJSON_GetObjectItemCaseSensitive(root, "value");
        using A = PanelAction;
        struct Operation {
            const char* name;
            A action;
            bool boolean = false;
        };
        static constexpr Operation ops[] = {
            {"night", A::Night, true},
            {"automatic", A::AutoNight, true},
            {"brightness", A::Brightness},
            {"network", A::Network, true},
            {"sleep", A::Sleep},
            {"wake", A::Wake},
            {"talk", A::Talk},
            {"previous", A::Previous},
            {"next", A::Next},
            {"vol_down", A::VolumeDown},
            {"vol_up", A::VolumeUp},
            {"dim", A::Dim},
            {"brighten", A::Brighten},
        };
        for (const auto& op : ops) {
            if (!cJSON_IsString(field) || strcmp(field->valuestring, op.name))
                continue;
            int value = -1;
            if (op.boolean) {
                if (!cJSON_IsBool(param))
                    break;
                value = cJSON_IsTrue(param) ? 1 : 0;
            } else if (op.action == A::Brightness) {
                if (!cJSON_IsNumber(param) || param->valuedouble != param->valueint ||
                    param->valueint < 10 || param->valueint > 100)
                    break;
                value = param->valueint;
            } else if (param) {
                break;
            }
            cJSON_Delete(root);
            Application::GetInstance().Schedule(
                [action = op.action, value]() { GetInstance().HandleControl(action, value); });
            return ESP_OK;
        }
        cJSON_Delete(root);
        Application::GetInstance().Schedule(
            [] { GetInstance().PublishDisplayState(false, "无效的屏幕操作"); });
        return ESP_OK;
    }

    if (strcmp(type->valuestring, "set_display_rotation") == 0) {
        const cJSON* degrees = cJSON_GetObjectItem(root, "degrees");
        if (!cJSON_IsNumber(degrees) || degrees->valuedouble != degrees->valueint ||
            !RobotLcdDisplay::IsRotationAngle(degrees->valueint)) {
            cJSON_Delete(root);
            return ESP_ERR_INVALID_ARG;
        }
        const int rotation = degrees->valueint;
        cJSON_Delete(root);
        Application::GetInstance().Schedule(
            [rotation]() { GetInstance().SetDisplayRotation(rotation); });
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

    if (strcmp(type->valuestring, "wake_setup") == 0) {
        const auto* request = cJSON_GetObjectItem(root, "action");
        const std::string action = cJSON_IsString(request) ? request->valuestring : "";
        const auto* trial = cJSON_GetObjectItem(root, "trial");
        const uint32_t trial_id =
            cJSON_IsNumber(trial) && trial->valuedouble >= 0 && trial->valuedouble <= UINT32_MAX
                ? static_cast<uint32_t>(trial->valuedouble)
                : 0;
        const auto* word = cJSON_GetObjectItem(root, "word");
        const auto* pinyin = cJSON_GetObjectItem(root, "pinyin");
        auto& app = Application::GetInstance();
        auto& audio = app.GetAudioService();
        auto operation = WakeSetupAction::Status;
        if (action == "start")
            operation = WakeSetupAction::Start;
        else if (action == "listen")
            operation = WakeSetupAction::Listen;
        else if (action == "custom")
            operation = WakeSetupAction::Custom;
        else if (action == "default")
            operation = WakeSetupAction::Default;
        else if (action == "cancel")
            operation = WakeSetupAction::Cancel;
        else if (action == "save")
            operation = WakeSetupAction::Save;
        else if (action == "language")
            operation = WakeSetupAction::SetLanguage;
        const bool needs_microphone =
            operation == WakeSetupAction::Start || operation == WakeSetupAction::Listen;
        WakeSetupStatus status;
        if (needs_microphone && (app.GetDeviceState() != kDeviceStateIdle ||
                                 app.IsMicrophoneStandby() || !audio.IsWakeWordRunning())) {
            status = audio.ConfigureWakeWord(WakeSetupAction::Status, 0, {}, {});
            status.error = "请先让机器人回到空闲状态，并开启麦克风。";
        } else {
            status = audio.ConfigureWakeWord(operation, trial_id,
                                             cJSON_IsString(word) ? word->valuestring : "",
                                             cJSON_IsString(pinyin) ? pinyin->valuestring : "");
        }
        cJSON_Delete(root);
        cJSON* reply = cJSON_CreateObject();
        if (reply == nullptr)
            return ESP_ERR_NO_MEM;
        cJSON_AddStringToObject(reply, "type", "wake_setup");
        cJSON_AddStringToObject(reply, "action", action.c_str());
        cJSON_AddBoolToObject(reply, "available", status.available);
        cJSON_AddBoolToObject(reply, "custom_enabled", status.custom_enabled);
        cJSON_AddBoolToObject(reply, "korean_available", status.korean_available);
        const char* language = status.language_mode == WakeLanguageMode::Korean ? "korean" :
            status.language_mode == WakeLanguageMode::Bilingual ? "bilingual" : "chinese";
        cJSON_AddStringToObject(reply, "language_mode", language);
        cJSON_AddBoolToObject(reply, "listening", status.listening);
        auto* active_words = cJSON_AddArrayToObject(reply, "active_words");
        if (active_words != nullptr) {
            for (const auto& active_word : audio.GetWakeWords()) {
                if (auto* item = cJSON_CreateString(active_word.c_str()); item != nullptr) {
                    if (!cJSON_AddItemToArray(active_words, item)) {
                        cJSON_Delete(item);
                    }
                }
            }
        }
        cJSON_AddStringToObject(reply, "saved_word", status.saved_word.c_str());
        cJSON_AddStringToObject(reply, "saved_pinyin", status.saved_pinyin.c_str());
        cJSON_AddStringToObject(reply, "korean_word", status.korean_word.c_str());
        cJSON_AddNumberToObject(reply, "trial", status.trial);
        cJSON_AddItemToObject(reply, "results",
                              cJSON_CreateIntArray(status.results.data(), status.results.size()));
        if (status.error)
            cJSON_AddStringToObject(reply, "error", status.error);
        char* json = cJSON_PrintUnformatted(reply);
        cJSON_Delete(reply);
        if (json == nullptr)
            return ESP_ERR_NO_MEM;
        httpd_ws_frame_t response = {};
        response.type = HTTPD_WS_TYPE_TEXT;
        response.payload = reinterpret_cast<uint8_t*>(json);
        response.len = strlen(json);
        const auto err = httpd_ws_send_frame(req, &response);
        cJSON_free(json);
        return err;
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
    config.max_uri_handlers = 11;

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
    const httpd_uri_t pinyin_uri = {
        .uri = "/wake-pinyin.js",
        .method = HTTP_GET,
        .handler = WakePinyinHandler,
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
        httpd_register_uri_handler(server, &pinyin_uri) != ESP_OK ||
        httpd_register_uri_handler(server, &websocket_uri) != ESP_OK ||
        httpd_register_uri_handler(server, &gateway_config_get_uri) != ESP_OK ||
        httpd_register_uri_handler(server, &gateway_config_post_uri) != ESP_OK ||
        httpd_register_uri_handler(server, &gateway_status_uri) != ESP_OK
#ifdef CONFIG_BILINGUAL_WAKE_WORD
        || !RegisterKoreanWakeSetup(server)
#endif
    ) {
        httpd_stop(server);
        ESP_LOGE(TAG, "Failed to register text chat handlers");
        return false;
    }

#ifdef CONFIG_KOREAN_WEB_WAKE_TEST
    const httpd_uri_t korean_wake_test_uri = {
        .uri = "/ko-wake-test",
        .method = HTTP_GET,
        .handler = KoreanWakeTestHandler,
        .user_ctx = nullptr,
    };
    if (httpd_register_uri_handler(server, &korean_wake_test_uri) != ESP_OK) {
        httpd_stop(server);
        ESP_LOGE(TAG, "Failed to register Korean browser wake test");
        return false;
    }
#endif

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

    if ((current_volume == 0) != (codec->output_volume() == 0)) {
        if (auto* display = Board::GetInstance().GetDisplay()) {
            display->UpdateStatusBar();
            display->ShowNotification(muted ? "喇叭已静音" : "喇叭已恢复", 1500);
        }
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
    if (auto* display = Board::GetInstance().GetDisplay()) {
        display->UpdateStatusBar();
        if (safe_volume == 0) {
            display->ShowNotification("喇叭已静音", 1500);
        } else {
            display->ShowNotification("音量 " + std::to_string(safe_volume) + "%", 1500);
        }
    }
    PublishAudioState();
}

void TextChatServer::SetMicrophoneStandby(bool standby) {
    Application::GetInstance().SetMicrophoneStandby(standby);
    if (auto* display = Board::GetInstance().GetDisplay()) {
        display->UpdateStatusBar();
        display->ShowNotification(standby ? "话筒已静音" : "话筒已恢复", 1500);
    }
    PublishMicrophoneState();
}

#ifdef CONFIG_ROBOT_CONTROL_BUTTONS
void TextChatServer::HandleVolumeButton(int step) {
    Application::GetInstance().Schedule([this, step]() {
        auto* codec = Board::GetInstance().GetAudioCodec();
        if (!codec) {
            PublishAudioState("当前硬件没有可用的音频输出");
            return;
        }
        const int current = codec->output_volume();
        const int audible = current > 0 ? current : unmuted_volume_;
        // A short press is always audible, including volume-down from mute.
        SetVolume(std::clamp(audible + step, 1, 100));
    });
}

void TextChatServer::HandleSpeakerMuteButton() {
    Application::GetInstance().Schedule([this]() { SetMuted(true); });
}

void TextChatServer::HandleMicMuteButton() {
    Application::GetInstance().Schedule([this]() {
        SetMicrophoneStandby(!Application::GetInstance().IsMicrophoneStandby());
    });
}

void TextChatServer::HandleStopButton() { StopCurrentAndReturnToIdle(true); }
#endif

void TextChatServer::StopCurrentAndReturnToIdle(bool restore_mic) {
    if (stop_in_progress_.exchange(true)) {
        PublishStopState();
        return;
    }
    PublishStopState();

    Application::GetInstance().Schedule([restore_mic]() {
        auto& app = Application::GetInstance();
        // Only the original physical reset button explicitly restores listening.
        if (restore_mic)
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
    if (app.IsMicrophoneStandby()) {
        PublishStopState("已停止，麦克风保持静音");
    } else if (app.GetDeviceState() == kDeviceStateIdle) {
        if (auto* display = Board::GetInstance().GetDisplay()) {
            display->UpdateStatusBar();
            display->ShowNotification("已恢复待唤醒", 1500);
        }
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

void TextChatServer::HandleControl(PanelAction action, int value) {
    using A = PanelAction;
    if (!display_ || !display_->HasPanel()) {
        PublishDisplayState(false, "当前屏幕不支持快捷控制");
        return;
    }
    auto& app = Application::GetInstance();
    auto* codec = Board::GetInstance().GetAudioCodec();
    const char* error = nullptr;
    switch (action) {
        case A::Stop:
            StopCurrentAndReturnToIdle();
            break;
        case A::Speaker:
            SetMuted(codec && codec->output_volume() != 0);
            break;
        case A::Microphone:
            SetMicrophoneStandby(!app.IsMicrophoneStandby());
            break;
        case A::VolumeDown:
        case A::VolumeUp:
            if (codec) {
                const int current = codec->output_volume();
                if (current > 0 || action == A::VolumeUp) {
                    SetVolume((current ? current : unmuted_volume_) +
                              (action == A::VolumeUp ? 5 : -5));
                }
            } else
                error = "音频不可用";
            break;
        case A::Talk:
            if (!app.IsMicrophoneStandby() && app.GetDeviceState() == kDeviceStateIdle) {
                display_->ApplyControl(A::Wake, -1);
                app.ToggleChatState();
            } else
                error = "请在待命且麦克风开启时唤醒";
            break;
        default:
            error = display_->ApplyControl(action, value);
            break;
    }
    PublishDisplayState(false, error, true);
}

void TextChatServer::RefreshControls() {
    if (!display_ || !display_->HasPanel())
        return;
    display_->RefreshControls();
    const auto& next = display_->controls();
    if (next.volume != last_panel_.volume)
        PublishAudioState();
    if (next.muted_mic != last_panel_.muted_mic)
        PublishMicrophoneState();
    if (next != last_panel_)
        PublishDisplayState(false, nullptr, true);
}

void TextChatServer::SetDisplayRotation(int degrees) {
    if (display_ == nullptr || !display_->SupportsRotation()) {
        PublishDisplayState(false, "当前屏幕配置不支持旋转");
        return;
    }
    const auto error = display_->SaveRotation(degrees);
    if (error == ESP_ERR_INVALID_STATE) {
        PublishDisplayState(false, "配网结束后可调整屏幕方向");
        return;
    }
    if (error != ESP_OK) {
        ESP_LOGW("TextChat", "Display rotation could not be saved: %s", esp_err_to_name(error));
        PublishDisplayState(false, "无法保存旋转角度");
        return;
    }
    PublishDisplayState(true);
}

void TextChatServer::PublishDisplayState(bool saved, const char* error, bool panel_only) {
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return;
    }
    const bool supported = display_ != nullptr && display_->SupportsRotation();
    cJSON_AddStringToObject(root, "type", panel_only ? "panel_state" : "display_state");
    cJSON_AddBoolToObject(root, "supported", supported);
    if (supported) {
        cJSON_AddNumberToObject(root, "degrees", display_->rotation_degrees());
    }
    if (display_ && display_->HasPanel()) {
        display_->RefreshControls();
        if (last_panel_.ip != display_->controls().ip)
            web_qr_ = BuildWebQr(display_->controls().ip);
        last_panel_ = display_->controls();
        const auto& p = last_panel_;
        cJSON_AddBoolToObject(root, "panel", true);
        cJSON_AddBoolToObject(root, "night", p.night);
        cJSON_AddBoolToObject(root, "automatic", p.automatic);
        cJSON_AddBoolToObject(root, "clock_valid", p.clock_valid);
        cJSON_AddBoolToObject(root, "asleep", p.asleep);
        cJSON_AddBoolToObject(root, "network", p.network);
        cJSON_AddBoolToObject(root, "idle", p.idle);
        cJSON_AddBoolToObject(root, "mic_muted", p.muted_mic);
        cJSON_AddNumberToObject(root, "volume", p.volume);
        cJSON_AddNumberToObject(root, "brightness", p.brightness);
        cJSON_AddNumberToObject(root, "page", p.page);
        cJSON_AddNumberToObject(root, "pages", p.pages);
        cJSON_AddStringToObject(root, "ssid", p.ssid.c_str());
        cJSON_AddStringToObject(root, "ip", p.ip.c_str());
        cJSON_AddStringToObject(root, "qr", web_qr_.c_str());
        cJSON_AddStringToObject(root, "touch", display_->touch_name());
    }
    cJSON_AddBoolToObject(root, "saved", saved);
    if (error != nullptr) {
        cJSON_AddStringToObject(root, "error", error);
    }
    char* json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json != nullptr) {
        QueueBroadcast(json);
    }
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
