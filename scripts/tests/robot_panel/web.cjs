// Run from the repository root. Uses only a loopback mock, no device or cloud.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const { chromium } = require('playwright');

async function run() {
    const source = fs.readFileSync('main/boards/bread-compact-wifi-lcd/text_chat_server.cc', 'utf8');
    const html = source.match(/R"html\(([\s\S]*?)\)html"/)[1];
    const browser = await chromium.launch({executablePath: process.env.CHROMIUM});
    try {
        const page = await browser.newPage({viewport: {width: 390, height: 844}});
        page.setDefaultTimeout(5000);
        const errors = [];
        page.on('pageerror', e => errors.push(e.message));
        await page.route('**/*', route => {
            const path = new URL(route.request().url()).pathname;
            if (path === '/') return route.fulfill({body: html, contentType: 'text/html; charset=utf-8'});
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
        sync({night: false, automatic: false, volume: 55});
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
        await page.locator('#panelTools summary').click();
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
