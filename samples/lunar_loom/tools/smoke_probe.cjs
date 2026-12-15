// Headed browser smoke test for Lunar Loom (WebGPU).
// Usage:
//   (cd dist/lunar_loom && python3 -m http.server 8787)
//   xvfb-run -a node samples/lunar_loom/tools/smoke_probe.cjs
// Env:
//   LUNAR_URL         page URL (default http://127.0.0.1:8787/index.html)
//   PLAYWRIGHT_PATH   module path to playwright (default: require('playwright'))
//   SHOT_DIR          where screenshots are written (default /tmp)
const path = require('path');
const pw = require(process.env.PLAYWRIGHT_PATH || 'playwright');
const { chromium } = pw;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const URL = process.env.LUNAR_URL || 'http://127.0.0.1:8787/index.html';
const SHOT = (name) => path.join(process.env.SHOT_DIR || '/tmp', name);

(async () => {
  const browser = await chromium.launch({
    headless: false,
    args: [
      '--enable-unsafe-webgpu', '--ignore-gpu-blocklist', '--enable-features=Vulkan',
      '--use-angle=vulkan', '--disable-vulkan-surface', '--no-sandbox',
      '--autoplay-policy=no-user-gesture-required',
    ],
  });
  const page = await browser.newPage({ viewport: { width: 1280, height: 720 } });
  const bad = [];
  page.on('console', (m) => { if (m.type() === 'error') bad.push(m.text()); });
  page.on('pageerror', (e) => bad.push('pageerror: ' + e.message));
  page.on('requestfailed', (r) => bad.push('requestfailed: ' + r.url()));
  page.on('response', (r) => { if (r.status() >= 400) bad.push('http ' + r.status() + ': ' + r.url()); });

  await page.goto(URL, { waitUntil: 'load', timeout: 60000 });
  await page.waitForFunction(() => !document.querySelector('#btn-start').disabled, null, { timeout: 20000 });
  await sleep(1800);
  const status = await page.evaluate(() => document.querySelector('#status-text').textContent);
  await page.screenshot({ path: SHOT('lunar_title.png') });

  await page.click('#btn-start');
  await sleep(3600);
  const audio = await page.evaluate(() => ({
    ready: !!(window.LunarAudio && window.LunarAudio.ready),
    state: window.LunarAudio && window.LunarAudio.ctx ? window.LunarAudio.ctx.state : 'none',
  }));
  await page.screenshot({ path: SHOT('lunar_intro.png') });

  // Hold left mouse and weave a square loop with WASD to trigger a purification.
  const hold = async (key, ms) => { await page.keyboard.down(key); await page.waitForTimeout(ms); await page.keyboard.up(key); };
  await page.mouse.move(760, 480);
  await page.mouse.down({ button: 'left' });
  await hold('KeyD', 760);
  await hold('KeyW', 760);
  await hold('KeyA', 760);
  await hold('KeyS', 760);
  await page.mouse.up({ button: 'left' });
  await sleep(350);
  await page.screenshot({ path: SHOT('lunar_closed.png') });

  // Pulse (right click) then Dash (Space while moving).
  await page.mouse.click(760, 480, { button: 'right' });
  await sleep(130);
  await page.screenshot({ path: SHOT('lunar_pulse.png') });
  await sleep(500);
  await page.keyboard.down('KeyD');
  await page.keyboard.press('Space');
  await sleep(110);
  await page.screenshot({ path: SHOT('lunar_dash.png') });
  await page.keyboard.up('KeyD');

  // Pause / resume via Escape, then mute toggle.
  await page.keyboard.press('Escape');
  await sleep(350);
  const paused = await page.evaluate(() => ({
    flag: !!window.__lunarPaused,
    hidden: document.querySelector('#pause-screen').classList.contains('hidden'),
  }));
  await page.screenshot({ path: SHOT('lunar_pause.png') });
  await page.keyboard.press('Escape');
  await sleep(350);
  const resumed = await page.evaluate(() => ({
    flag: !!window.__lunarPaused,
    hidden: document.querySelector('#pause-screen').classList.contains('hidden'),
  }));
  await page.click('#btn-mute');
  await sleep(150);
  const muted = await page.evaluate(() => window.LunarAudio.muted);
  await page.click('#btn-mute');

  console.log(JSON.stringify({ status, audio, paused, resumed, muted }));
  console.log('BAD:', bad.length ? bad.join(' | ') : 'none');
  await browser.close();
  if (bad.length) process.exit(1);
})();
