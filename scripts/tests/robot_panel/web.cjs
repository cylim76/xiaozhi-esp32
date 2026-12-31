// Run from the repository root. Uses only a loopback mock, no device or cloud.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const { chromium } = require('playwright');


async function testOffice(page, el, waitText) {
    const saves = [];
    let enabled = false, configured = false;
    let fail = true, codes = 0, reads = 0;
    let speak=true, approved=false, retrying=false;
    const status = () => ({office:true, enabled, configured, speak, device:configured?'1234abcd':'',
        state:enabled ? (retrying ? 'retrying' : approved ? 'approved' : 'pending') : 'off',
        detail:retrying ? 'DNS' : '',last_error:approved ? 'DNS' : '',last_was_check:true});
    await page.route('**/api/inventory/config', async route => {
        const request = route.request();
        assert.equal(request.headers()['x-robot-screen'], '1');
        if (request.method() === 'GET') {
            reads++;
            return route.fulfill({json:status()});
        }
        const body = request.postDataJSON();
        if (body.action === 'code') {
            codes++;
            return route.fulfill({json:{ok:true}});
        }
        saves.push(body);
        if (body.enabled && fail)
            return route.fulfill({status:400, body:'无法连接 EnterpriseAI Server，请检查公司网络。'});
        speak = body.speak;
        enabled = body.enabled;
        if (enabled) configured = !body.clear && !body.usb_only;
        return route.fulfill({json:{...status(),message:enabled ? '设备已登记，请批准。' : '已关闭办公助手。'}});
    });
    const toggle = page.getByRole('switch',{name:'启用办公助手'});
    const fillCode = async () => {
        await el('officeCode').click();
        await waitText('inventoryResult','60 秒');
        await el('inventoryCode').fill('0025');
    };
    assert.equal(await el('inventoryTab').innerText(), '办公助手');
    await el('inventoryTab').click();
    await waitText('officeState','当前已关闭');
    assert(!await toggle.isChecked());
    assert(await el('inventoryAddress').isHidden());
    const box = await toggle.boundingBox();
    await page.mouse.move(box.x + 7, box.y + 12);
    await page.mouse.down();
    await page.mouse.move(box.x + 38, box.y + 12, {steps:5});
    await page.mouse.up();
    await waitText('officeState','立即开启');
    assert(await toggle.isChecked());
    await el('inventorySave').click();
    await waitText('inventoryResult','请输入');
    assert.equal(saves.length,0);
    await el('inventoryAddress').fill('http://office.example');
    await el('inventorySave').click();
    await waitText('inventoryResult','HTTPS');
    assert.equal(saves.length,0);
    await el('inventoryAddress').fill('http://192.168.1.5:18080');
    await waitText('inventoryResult','明文');
    await el('inventorySave').click();
    await waitText('inventoryResult','4 位数字');
    assert.equal(await el('inventoryCode').getAttribute('inputmode'),'numeric');
    await el('officeSpeak').click();
    await el('inventoryAddress').fill('https://office.example/api/');
    assert(!await el('inventoryResult').evaluate(el => el.hasAttribute('data-error')));
    for (const width of [320, 390, 900]) {
        await page.setViewportSize({width,height:760});
        assert(await el('inventoryPanel').evaluate(p => p.scrollWidth <= p.clientWidth + 1));
    }
    await fillCode();
    await el('inventorySave').click();
    await waitText('inventoryResult','无法连接 EnterpriseAI Server');
    assert.equal(await el('inventoryCode').inputValue(),'');
    assert.equal(await el('inventoryAddress').inputValue(),'https://office.example/api/');
    assert.equal(saves[0].code,'0025');
    assert(!enabled && await el('inventorySave').isEnabled());
    fail = false;
    await fillCode();
    await el('inventorySave').click();
    await waitText('officeSummary','等待批准');
    assert(!(await el('officeSpeak').isChecked()));
    assert((await el('officeSummary').innerText()).includes('1234abcd'));
    assert((await el('inventoryResult').innerText()).includes('设备已登记'));
    assert(enabled && configured && await toggle.isChecked());
    assert.equal(saves[1].address,'https://office.example/api/');
    assert.equal(await el('inventoryAddress').inputValue(),'');
    retrying=true;
    await waitText('officeSummary','正在重试 · 编号 1234abcd · DNS');
    retrying=false;
    approved=true;
    await waitText('officeSummary','已批准');
    await waitText('officeSummary','最近一次连接检查失败 · DNS');
    assert(reads >= 2);
    fail = true;
    await el('inventoryAddress').fill('https://new.example');
    await toggle.click();
    await fillCode();
    await el('inventorySave').click();
    await waitText('officeState','当前已关闭');
    assert.deepEqual(saves[2],{enabled:false,address:'',code:'0025',speak:false});
    assert(!enabled && configured && !await toggle.isChecked());
    assert.equal(codes,3);
    // Simulate the same device being enabled from the touchscreen.
    enabled=true;
    await waitText('officeState','当前已开启');
    assert(await toggle.isChecked());
    await el('displayTab').click();
    console.log('PASS office live sync, 4-digit code, API errors, approval, speech and offline disable');
}

async function testMirror(page, el) {
    const taps = [];
    let polls = 0, mode = 0, layout = 1, w = 240, h = 320, fixture;
    const touch = (x, y) => page.touchscreen.tap(x, y);
    const canvas = el('mirrorCanvas');
    const status = text => el('mirrorStatus').filter({hasText: text}).waitFor();
    const frame = () => {
        if (fixture) return fixture;
        const bytes = Buffer.alloc(16 + (mode === 2 ? 0 : mode === 1 ? 8 : w * h * 2));
        bytes.write('XZ', 0);
        bytes[2] = 1;
        bytes[3] = mode;
        bytes.writeUInt16LE(w, 4);
        bytes.writeUInt16LE(h, 6);
        bytes.writeUInt32LE(layout, 8);
        bytes.writeUInt32LE(layout, 12);
        if (mode === 1) {
            bytes.writeUInt16LE(38400, 16);
            bytes.writeUInt16LE(0xf800, 18);
            bytes.writeUInt16LE(38400, 20);
            bytes.writeUInt16LE(0x07e0, 22);
        } else if (!mode) {
            bytes.fill(Buffer.from([31, 0]), 16);
        }
        return bytes;
    };
    await page.route('**/api/screen', route => {
        const req = route.request(), data = req.postDataBuffer();
        assert.equal(req.method(), 'POST');
        assert.equal(req.headers()['x-robot-screen'], '1');
        assert.equal(req.headers().origin, 'http://robot.test');
        if (data.length === 12 || data.length === 20) {
            taps.push(Array.from({length:data.length / 4}, (_,i) => data.readUInt32LE(4*i)));
            return route.fulfill({status: 204});
        }
        assert.equal(data.length, 4);
        polls++;
        if (mode === -1) return route.abort();
        if (mode === 403) return route.fulfill({status: 403});
        if (mode === 202) return route.fulfill({status: 202});
        if (data.readUInt32LE() === layout) return route.fulfill({status: 204});
        return route.fulfill({body: frame(), contentType: 'application/octet-stream'});
    });
    const pixel = y => canvas.evaluate((c, y) => [...c.getContext('2d').getImageData(2, y, 1, 1).data], y);
    const waitForTaps = async count => {
        for (let i = 0; i < 50 && taps.length < count; i++) await page.waitForTimeout(20);
        assert.equal(taps.length, count);
    };
    assert.equal(polls, 0);
    await el('mirrorOpen').click();
    await status('实时画面');
    assert.deepEqual(await pixel(5), [0, 0, 255, 255]);
    let count = 0;
    for (const [width, height] of [[320, 660], [390, 844], [844, 390], [900, 740]]) {
        await page.setViewportSize({width, height});
        // Wait for the resized dialog and its pointer target to be painted.
        await page.evaluate(() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve))));
        const rect = await canvas.boundingBox();
        assert(rect.x >= 0 && rect.y > 0 && rect.y + rect.height < height);
        assert(Math.abs(rect.width / rect.height - w / h) < 0.01);
        assert(await page.locator('header').evaluate(e => e.scrollWidth <= e.clientWidth));
        const x = Math.round(rect.x + rect.width * .84), y = Math.round(rect.y + rect.height * .12);
        await touch(x, y);
        await waitForTaps(++count);
        const [gen, px, py] = taps.at(-1);
        assert.equal(layout, gen);
        assert(Math.abs(px - w * .84) < 2 && Math.abs(py - h * .12) < 2);
        for (const [from, to] of [[.8,.2],[.2,.8]]) {
            const cy = rect.y + rect.height * .72;
            await page.mouse.move(rect.x + rect.width * from, cy);
            await page.mouse.down();
            await page.mouse.move(rect.x + rect.width * to, cy, {steps:6});
            await page.mouse.up();
            await waitForTaps(++count);
            const [id, sx, sy, ex, ey] = taps.at(-1);
            assert.equal(id, layout);
            assert(Math.abs(sx - w * from) < 2 && Math.abs(ex - w * to) < 2);
            assert.equal(sy, ey);
            assert(Math.abs(sy - h * .72) < 2);
        }
        [w, h] = [h, w];
        mode = 1;
        layout++;
        await el('mirrorSize').filter({hasText: w + ' × ' + h}).waitFor();
        assert.deepEqual(await pixel(5), [255, 0, 0, 255]);
        assert.deepEqual(await pixel(h - 5), [0, 255, 0, 255]);
    }
    mode = 2;
    layout++;
    await status('已息屏');
    await canvas.tap();
    await waitForTaps(++count);
    mode = 403;
    await status('已暂停');
    await canvas.tap();
    await page.waitForTimeout(150);
    assert.equal(taps.length, count);
    assert.deepEqual(await pixel(5), [0, 0, 0, 255]);
    mode = -1;
    await status('连接中断');
    mode = 202;
    await status('同步中');
    mode = 0;
    layout++;
    await status('实时画面');
    await page.keyboard.press('Escape');
    await el('mirror').waitFor({state: 'hidden'});
    await page.waitForTimeout(100);
    const stopped = polls;
    await page.waitForTimeout(320);
    assert.equal(stopped, polls);
    await el('mirrorSettings').click();
    await status('实时画面');
    if (process.env.PANEL_SCREEN_DIR) {
        const dir = process.env.PANEL_SCREEN_DIR;
        await page.setViewportSize({width: 390, height: 844});
        for (const name of ['face0', 'drawer3', 'clock0', 'clock3', 'clocknight3', 'lines3']) {
            fixture = fs.readFileSync(dir + '/' + name + '.screen');
            layout = fixture.readUInt32LE(8);
            await page.waitForFunction(([w, h]) => {
                const c = document.getElementById('mirrorCanvas');
                return c.width === w && c.height === h && c.getContext('2d').getImageData(
                    0, 0, 1, 1).data[2] !== 255;
            }, [fixture.readUInt16LE(4), fixture.readUInt16LE(6)]);
            await page.waitForTimeout(320);
            await page.screenshot({path: dir + '/' + name + '.png'});
        }
    }
    await el('mirrorClose').click();
    console.log('PASS virtual taps, horizontal weather swipes, scaling, RGB565/RLE, privacy and reconnect');
}


async function testWeather(page, el, waitText) {
    const actions = [];
    let state = {mode: 'auto', city: '测试市', weather: '晴  21°C'};
    await page.route('**/api/weather', route => {
        const req = route.request();
        assert.equal(req.method(), 'POST');
        assert.equal(req.headers()['x-robot-screen'], '1');
        const data = req.postDataJSON();
        actions.push(data);
        if (data.action === 'clear') state = {mode: 'off'};
        if (data.action === 'auto') state = {mode: 'auto', waiting: true};
        if (data.action === 'set') state = {mode: 'fixed', city: data.city, waiting: true};
        return route.fulfill({json: state});
    });
    await page.route('https://geocoding-api.open-meteo.com/**', route => {
        const url = new URL(route.request().url());
        assert.equal(url.searchParams.get('name'), '测试');
        return route.fulfill({headers: {'Access-Control-Allow-Origin': '*'}, json: {results: [
            {name: '测试甲', latitude: 12, longitude: 34},
            {name: '测试乙', latitude: -12.356, longitude: 34.223, country: '测试'}
        ]}});
    });
    await el('weatherSettings').locator('summary').click();
    await waitText('weatherSaved', '自动定位 · 测试市 · 晴');
    await el('weatherLocate').click();
    await waitText('weatherNote', '请在下方搜索城市');
    await el('weatherCity').fill('测试');
    await el('weatherSearch').click();
    await el('weatherOptions').selectOption('1');
    assert.deepEqual(actions, [{action: 'status'}]);
    await el('weatherSave').click();
    await waitText('weatherSaved', '手动位置 · 测试乙');
    assert.deepEqual(actions.at(-1), {action: 'set', city: '测试乙', lat10: -124,
        lon10: 342, open_meteo: true});
    await el('weatherClear').click();
    await waitText('weatherSaved', '天气已关闭');
    await el('weatherAuto').click();
    await waitText('weatherSaved', '自动定位 · 等待');
    await page.evaluate(() => {
        Object.defineProperty(window, 'isSecureContext', {value: true});
        Object.defineProperty(navigator, 'geolocation', {
            value: {getCurrentPosition: fn => fn({coords: {latitude: 20.019, longitude: -49.991}})}
        });
    });
    await el('weatherLocate').click();
    await waitText('weatherNote', '核对位置');
    await el('weatherSave').click();
    await waitText('weatherSaved', '手动位置 · 当前位置');
    assert.deepEqual(actions.at(-1), {action: 'set', city: '当前位置', lat10: 200,
        lon10: -500, open_meteo: true});
    await el('weatherSettings').locator('summary').click();
    console.log('PASS automatic weather, city selection, approximate phone location, clear and restore');
}


async function testAgenda(page,el,waitText){
    const state={ok:true,clock:'2026-12-23 15:00',start:8,end:21,enabled:false,bird:false,items:[]};
    const commands=[];
    await page.route('**/api/reminders',route=>{
        const request=route.request(),data=request.postDataJSON();
        assert.equal(request.headers()['x-robot-screen'],'1');
        if(data.action!=='status')commands.push(data);
        if(data.action==='chime')Object.assign(state,data);
        if(data.action==='add')state.items.push({...data,id:1,enabled:true,pending:false});
        if(data.action==='edit')Object.assign(state.items[0],data);
        if(data.action==='later')Object.assign(state.items[0],{pending:false,resume:'15:10'});
        if(data.action==='toggle')state.items[0].enabled=data.enabled;
        if(data.action==='delete')state.items=[];
        return route.fulfill({json:state});
    });
    await el('clockTab').click();
    await waitText('robotTime','15:00');
    for(const width of [320,390,900]){
        await page.setViewportSize({width,height:780});
        assert(await el('clockPanel').evaluate(p=>p.scrollWidth<=p.clientWidth+1));
    }
    await el('chimeEnabled').check();
    await el('chimeStart').selectOption('22');await el('chimeEnd').selectOption('7');
    await el('chimeStyle').selectOption('bird');
    await waitText('chimeRange','10 次');
    await el('saveChime').click();await waitText('agendaNote','已保存');
    assert.deepEqual(commands.at(-1),{action:'chime',enabled:true,bird:true,start:22,end:7});
    await el('agendaText').fill('<b>喝水</b>');await el('agendaRepeat').selectOption('weekdays');
    await el('agendaAt').fill('15:00');await el('saveAgenda').click();
    await waitText('agendaList','<b>喝水</b>');
    assert.equal(await el('agendaList').locator('b b').count(),0);
    const click=name=>el('agendaList').getByText(name,{exact:true}).click();
    await click('编辑');await el('agendaText').fill('休息');await el('saveAgenda').click();
    await waitText('agendaList','休息');
    await click('暂停');await waitText('agendaList','已停用');
    await click('启用');await waitText('agendaList','已启用');
    state.items[0].pending=true;
    await el('agendaReload').click();
    await click('10 分钟后');await waitText('agendaList','15:10');
    page.once('dialog',d=>d.accept());
    await click('删除');await waitText('agendaList','暂无提醒');
    await el('displayTab').click();
    console.log('PASS hourly interval, sound, reminder add/edit/pause/enable/snooze/delete');
}

async function testChineseWake(page, el, send, messages, waitText) {
    await el('wakeTab').click();
    const saved = {type:'wake_setup', available:true, custom_enabled:true, trial:0,
        language_mode:'bilingual', korean_available:true, korean_word:'오픈클로',
        saved_word:'小智管家', saved_pinyin:'xiao zhi guan jia', results:[0,0,0],
        active_words:['小智管家','오픈클로']};
    const reply = (action, changes={}) => send({...saved, action, ...changes});
    const command = async (button, action, trial=0, extra={}) => {
        const start = messages.length;
        await el(button).click();
        for (let i=0; i<60; ++i) {
            const req = messages.slice(start).find(m=>m.type==='wake_setup' && m.action===action);
            if (req) {
                assert.deepEqual(req, {type:'wake_setup', action, trial, ...extra});
                return;
            }
            await page.waitForTimeout(15);
        }
        assert.fail('No wake request for ' + action);
    };
    reply('status');
    await waitText('currentChineseWake', saved.saved_word);
    assert.equal(await el('customWakePinyin').inputValue(), saved.saved_pinyin);
    const mode = el('wakeSetupMode');
    await mode.selectOption('default');
    await command('useDefaultWake', 'default');
    reply('default', {custom_enabled:false,active_words:['你好小智','Hi ESP',saved.korean_word]});
    await waitText('currentChineseWake','你好小智');
    await mode.selectOption('custom');
    await command('useSavedWake','custom');
    reply('custom');
    await waitText('currentChineseWake',saved.saved_word);
    assert(await el('enableKoreanWake').isChecked());
    assert(await el('enableChineseWake').isChecked());
    await el('customWakeWord').fill('小智同学');
    assert.equal(await el('customWakePinyin').inputValue(), 'xiao zhi tong xue');
    const draft = {word:'小智同学', pinyin:'xiao zhi tong xue'};
    await command('startWakeTrial','start',0,draft);
    reply('start',{trial:41});
    await el('wakeTrial').waitFor();
    assert(await el('saveWakeTrial').isDisabled());
    assert(await el('enableChineseWake').isDisabled());
    await command('cancelWakeTrial','cancel',41);
    reply('cancel');
    await el('wakeTrial').waitFor({state:'hidden'});
    assert.equal(await el('currentChineseWake').textContent(), saved.saved_word);
    await command('startWakeTrial','start',0,draft);
    reply('start',{trial:42});
    for (const results of [[-1,0,0],[-1,1,0],[-1,1,-1]]) {
        await command('listenWakeTrial','listen',42);
        reply('status',{trial:42,results});
        if (results.includes(0)) {
            await page.waitForFunction(()=>!document.querySelector('#listenWakeTrial').disabled);
            assert(await el('saveWakeTrial').isDisabled());
        }
    }
    await command('saveWakeTrial','save',42);
    reply('save',{saved_word:draft.word,saved_pinyin:draft.pinyin,
                  active_words:[draft.word,saved.korean_word]});
    await waitText('currentChineseWake',draft.word);
    assert(await el('wakeTrial').isHidden());
    await el('displayTab').click();
    await waitText('quickVolume','35%');
    console.log('PASS Chinese default/custom switch, offline pinyin, trial, cancel and save');
}

async function run() {
    const board = 'main/boards/bread-compact-wifi-lcd/';
    const source = fs.readFileSync(board + 'text_chat_server.cc', 'utf8');
    // The mock server doesn't exercise ESP-IDF's route table. Count both optional features.
    const korean = fs.readFileSync(board + 'korean_wake_setup.cc', 'utf8');
    const slots = Number(source.match(/config\.max_uri_handlers\s*=\s*(\d+)/)[1]);
    const routes = (source + korean).match(/\bhttpd_register_uri_handler\s*\(/g).length;
    assert(slots >= routes, 'HTTP handler limit is too low for bilingual firmware');
    console.log('PASS HTTP route capacity', routes, '/', slots);
    const html = source.match(/R"html\(([\s\S]*?)\)html"/)[1];
    const browser = await chromium.launch({executablePath: process.env.CHROMIUM});
    try {
        const page = await browser.newPage({hasTouch: true, viewport: {width: 390, height: 844}});
        page.setDefaultTimeout(5000);
        const errors = [];
        page.on('pageerror', e => errors.push(e.message));
        await page.route('**/*', route => {
            const path = new URL(route.request().url()).pathname;
            if (path === '/') return route.fulfill({body: html, contentType: 'text/html; charset=utf-8'});
            if (path === '/wake-pinyin.js') return route.fulfill({
                body:fs.readFileSync(board + 'vendor/wake_pinyin.js'), contentType:'application/javascript'});
            if (path === '/api/gateway/config') return route.fulfill({json: {token_configured: false}});
            return route.fulfill({body: ''});
        });
        const state = {panel: true, supported: true, degrees: 0, night: false, automatic: false,
            asleep: false, network: false, clock_valid: false, idle: true, mic_muted: false,
            volume: 35, brightness: 75, pages: 2, page: 1, ip: '192.0.2.12', ssid: '<b>example</b>',
            touch: 'CST836U 未连接或未响应', qr: '1'.repeat(625)};
        const messages = [];
        let socket;
        const send = body => socket.send(JSON.stringify(body));
        const sync = changes => send({...Object.assign(state, changes), type: 'panel_state'});
        await page.routeWebSocket('ws://robot.test/ws', ws => {
            socket = ws;
            ws.onMessage(raw => {
                const m = JSON.parse(raw);
                messages.push(m);
                if (m.type === 'display_state') send({...state, type: m.type});
                if (m.type === 'stop_state' || m.type === 'stop_current') {
                    send({type: 'stop_state', working: false});
                }
            });
        });
        const el = id => page.locator('#' + id);
        const action = name => page.locator('[data-action="' + name + '"]');
        const waitText = (id, text) => el(id).filter({hasText: text}).waitFor();
        const click = async (button, expected) => {
            const index = messages.length;
            await button.click();
            for (let i = 0; i < 50 && messages.length === index; i++) await page.waitForTimeout(20);
            assert.deepEqual(messages[index], expected);
        };
        const command = (button, action, value) => click(button, value === undefined
            ? {type: 'panel_control', action} : {type: 'panel_control', action, value});
        await page.goto('http://robot.test/');
        const draft = '好'.repeat(360);
        await el('input').fill(draft);
        await el('send').click();
        await waitText('messages', '输入内容过长');
        assert.equal(await el('input').inputValue(), draft);
        assert(!messages.some(m => m.type === 'chat'));
        await el('input').fill('你好');
        await click(el('send'), {type:'chat', text:'你好'});
        send({role:'system', text:'小智云端限制文字长度，请改用语音提问。'});
        await waitText('messages','请改用语音提问');
        await el('input').fill('几点了');
        await click(el('send'), {type:'chat', text:'几点了'});
        send({role:'assistant', text:'现在是下午三点。'});
        await waitText('messages','现在是下午三点');
        console.log('PASS idle chat, UTF-8 draft limits, rejection and retry');
        await page.getByRole('button', {name: '设置', exact: true}).click();
        await el('displayTab').click();
        await waitText('quickVolume', '35%');
        for (const width of [320, 390, 900]) {
            await page.setViewportSize({width, height: 780});
            const row = page.locator('#panelPad button[id]');
            assert.deepEqual(await row.allTextContents(), ['', '', '', '']);
            assert.equal(new Set(await row.evaluateAll(bs => bs.map(b => b.offsetTop))).size, 1);
            assert(await el('displayPanel').evaluate(p => p.scrollWidth <= p.clientWidth + 1));
        }
        await testOffice(page, el, waitText);
        await testChineseWake(page, el, send, messages, waitText);
        await testMirror(page, el);
        await testWeather(page, el, waitText);
        await testAgenda(page, el, waitText);
        await el('displayAngle').selectOption('90');
        sync({volume: 55, brightness: 65, mic_muted: true, night: true, touch: 'CST836U（0x15 已响应）'});
        await waitText('quickVolume', '55%');
        assert.equal(await el('displayAngle').inputValue(), '90');
        assert.equal(await el('quickNight').getAttribute('aria-pressed'), 'true');
        assert.equal(await el('quickMic').getAttribute('aria-pressed'), 'true');
        assert(await action('talk').isDisabled());
        await click(el('quickStop'), {type: 'stop_current'});
        await click(el('quickMic'), {type: 'set_microphone_standby', standby: false});
        sync({mic_muted: false});
        await command(action('talk'), 'talk');
        await click(el('quickMute'), {type: 'set_muted', muted: true});
        sync({volume: 0});
        await waitText('quickVolume', '0%');
        assert(await action('vol_down').isDisabled());
        await command(el('automaticNight'), 'automatic', true);
        sync({automatic: true});
        await waitText('nightHint', '等待机器人校时');
        await command(el('quickNight'), 'night', false);
        sync({night: false, automatic: true, override_active: true, clock_valid: true});
        await waitText('nightHint', '22:00 切回夜间');
        assert(await el('automaticNight').isChecked());
        sync({night: true});
        await waitText('nightHint', '07:00 切回日间');
        await command(el('automaticNight'), 'automatic', false);
        sync({night: false, automatic: false, override_active: false, volume: 55});
        await waitText('nightHint', '自动切换已关闭');
        for (const name of ['dim', 'brighten', 'vol_up', 'vol_down', 'next']) {
            await command(action(name), name);
            sync({});
        }
        sync({page: 2});
        await command(action('previous'), 'previous');
        await command(el('quickSleep'), 'sleep');
        sync({asleep: true});
        await waitText('quickSleep', '点亮屏幕');
        await command(el('quickSleep'), 'wake');
        sync({asleep: false});
        await command(el('quickNetwork'), 'network', true);
        sync({network: true});
        await waitText('quickNetwork', '返回主屏');
        await el('panelTools').getByText('网络和触控信息', {exact: true}).click();
        await waitText('quickInfo', '0x15 已响应');
        assert.equal(await el('quickInfo').locator('b').count(), 0);
        assert(await el('quickQr').isVisible());
        sync({qr: '', ip: '', ssid: ''});
        await el('quickQr').waitFor({state: 'hidden'});
        await socket.close();
        await el('panelTools').waitFor({state: 'hidden'});
        await waitText('quickVolume', '55%');
        assert.deepEqual(errors, []);
        console.log('PASS web layout, controls, simulated screen updates, QR visibility, reconnect');
    } finally {
        await browser.close();
    }
}
run().catch(e => { console.error(e); process.exitCode = 1; });
