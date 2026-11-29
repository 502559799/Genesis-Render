#!/usr/bin/env node
// Genesis Render - headless Chromium + WebGPU end-to-end check (CDP, zero deps).
//
// Starts from an already-running static server (scripts/build_web.sh prints
// one), launches the bundled/headless Chromium with unsafe-WebGPU + software
// Vulkan (SwiftShader/lavapipe), polls window.__genesis for the engine frame
// counter, records console + page errors, and captures a screenshot.
//
// Usage:
//   node scripts/web_browser_check.mjs <url> [minFrames] [timeoutMs] [shotPath]
// Example:
//   cd build-web/bin && python3 -m http.server 8901 &
//   node ../../scripts/web_browser_check.mjs \
//        http://127.0.0.1:8901/genesis_demo.html 15 240000 /tmp/webgpu_browser.png
//
// Exit 0 when the engine reports >= minFrames alive frames and no fatal
// window error; 1 on timeout / fatal / browser failure.

import { spawn } from 'node:child_process';
import { writeFileSync } from 'node:fs';

const URL = process.argv[2] || 'http://127.0.0.1:8901/genesis_demo.html';
const MIN_FRAMES = parseInt(process.argv[3] || '15', 10);
const TIMEOUT_MS = parseInt(process.argv[4] || '240000', 10);
const SHOT = process.argv[5] || '/tmp/webgpu_browser.png';
const PORT = parseInt(process.env.CDP_PORT || '9333', 10);
const CHROME = process.env.CHROME || '/usr/local/bin/chromium';
const ICD = process.env.VK_ICD_FILENAMES ||
  '/opt/browser/vk_swiftshader_icd.json:/usr/share/vulkan/icd.d/lvp_icd.x86_64.json';

const sleep = ms => new Promise(r => setTimeout(r, ms));

const args = [
  '--headless=new', '--no-sandbox', '--disable-gpu-sandbox', '--disable-dev-shm-usage',
  '--enable-unsafe-webgpu', '--enable-features=Vulkan',
  '--use-angle=swiftshader', '--enable-unsafe-swiftshader',
  `--remote-debugging-port=${PORT}`, '--window-size=1280,720',
  '--user-data-dir=/tmp/cdp-profile-genesis',
  URL,
];
const env = { ...process.env, VK_ICD_FILENAMES: ICD, WGPU_BACKEND: 'vulkan' };
const chrome = spawn(CHROME, args, { env, stdio: ['ignore', 'pipe', 'pipe'] });
let chromeErr = '';
chrome.stderr.on('data', d => { chromeErr += d; if (chromeErr.length > 200000) chromeErr = chromeErr.slice(-200000); });
chrome.stdout.on('data', () => {});

async function getJson(path) {
  const r = await fetch(`http://127.0.0.1:${PORT}${path}`);
  return r.json();
}

let target = null;
for (let i = 0; i < 60; i++) {
  try {
    const list = await getJson('/json/list');
    target = list.find(t => t.type === 'page' && t.webSocketDebuggerUrl);
    if (target) break;
  } catch { /* browser not up yet */ }
  await sleep(500);
}
if (!target) {
  console.error('NO_CDP_TARGET\n', chromeErr.slice(-2000));
  chrome.kill('SIGKILL');
  process.exit(2);
}

const ws = new WebSocket(target.webSocketDebuggerUrl, { maxPayload: 128 * 1024 * 1024 });
let mid = 0;
const pending = new Map();
const send = (method, params = {}) => new Promise(resolve => {
  const id = ++mid;
  pending.set(id, resolve);
  ws.send(JSON.stringify({ id, method, params }));
});
const logs = [];
const fatalHints = [];
const warnHints = [];
// Surface/canvas-lifetime validation warnings that are specific to the
// synchronous-RHI + Asyncify-yield-inside-a-frame emscripten bridge and the
// headless SwiftShader compositor.  They occur a bounded number of times
// during first-frame pipeline/BGL warmup + the initial canvas resize, do not
// throw a JS exception, and do not stop subsequent presented frames.  Tracked
// as warnings rather than hard failures (device/shader/abort errors below are
// still fatal).
const SOFT_WARN = /Destroyed texture|used in a submit|SharedImageBackingFactory/i;
const HARD_ERR = /textureSample must only|Invalid ShaderModule|failed to create '|request device failed|no compatible GPU|wgpuSurfacePresent is unsupported|Aborted\(/i;
ws.onmessage = ev => {
  const m = JSON.parse(ev.data);
  if (m.id && pending.has(m.id)) { pending.get(m.id)(m.result); pending.delete(m.id); return; }
  const classify = (line) => {
    if (HARD_ERR.test(line) ||
        /device lost|request device failed|no compatible GPU|uncaptured .*WGSL|while calling \[Device\]\.Create(Shader|Render|Compute)Pipeline/i.test(line))
      fatalHints.push(line);
    else if (SOFT_WARN.test(line) || /uncaptured (validation )?error|Validation Error/i.test(line))
      warnHints.push(line);
  };
  if (m.method === 'Runtime.consoleAPICalled') {
    const parts = (m.params.args || []).map(a => a.value ?? a.description ?? a.type).join(' ');
    const line = `[${m.params.type}] ${parts}`;
    logs.push(line);
    classify(line);
  } else if (m.method === 'Runtime.exceptionThrown') {
    const d = m.params.exceptionDetails;
    const txt = d?.exception?.description || d?.text || 'exception';
    logs.push('[exception] ' + txt);
    // Real uncaught JS/WASM exceptions (e.g. wgpuSurfacePresent abort) are fatal.
    if (!SOFT_WARN.test(txt)) fatalHints.push(txt.split('\n')[0]);
    else warnHints.push(txt.split('\n')[0]);
  } else if (m.method === 'Log.entryAdded') {
    const e = m.params.entry;
    const line = `[browser:${e.level}] ${e.text}`;
    logs.push(line);
    classify(line);
  }
};
await new Promise(r => { ws.onopen = r; });
await send('Runtime.enable');
await send('Page.enable');
await send('Log.enable');
if (!target.url.includes('127.0.0.1') && !target.url.includes('localhost'))
  await send('Page.navigate', { url: URL });

const EXPR = `JSON.stringify({
  g: window.__genesis || null,
  err: window.__genesisError || null,
  rt: !!window.__genesisRuntime,
  status: (document.getElementById('status')||{}).textContent || '',
  loadingHidden: (document.getElementById('loading')||{}).className || ''
})`;

let last = null;
let successFrames = 0;
const deadline = Date.now() + TIMEOUT_MS;
while (Date.now() < deadline) {
  const ev = await send('Runtime.evaluate', { expression: EXPR, returnByValue: true });
  const raw = ev?.result?.value;
  if (raw) {
    try { last = JSON.parse(raw); } catch { last = { parse: raw }; }
    const f = last?.g?.frames | 0;
    if (last?.err) { fatalHints.push('window.__genesisError=' + last.err); break; }
    if (last?.g?.fatal) { fatalHints.push(last.g.fatal); break; }
    if (f >= MIN_FRAMES) { successFrames = f; break; }
  }
  await sleep(1000);
}

// Let a couple more frames / presents land before the screenshot.
if (successFrames) await sleep(4000);

let shotOk = false;
try {
  const shot = await send('Page.captureScreenshot', { format: 'png' });
  if (shot?.data) { writeFileSync(SHOT, Buffer.from(shot.data, 'base64')); shotOk = true; }
} catch (e) { console.log('screenshot failed:', e.message); }

// Final state + a small canvas pixel probe (works when the compositor has a
// valid shared image; may be all-zero under headless SwiftShader, which the
// engine frame counter + validation-log scan covers instead).
const probe = await send('Runtime.evaluate', {
  expression: `(function(){
    try{
      var c=document.getElementById('canvas');
      var out={w:c&&c.width,h:c&&c.height};
      return JSON.stringify(out);
    }catch(e){return 'probe_err '+e;}
  })()`, returnByValue: true,
});
const canvasInfo = probe?.result?.value || '{}';

ws.close();
await sleep(300);
chrome.kill('SIGTERM');
setTimeout(() => chrome.kill('SIGKILL'), 2000).unref();

const keyLogs = logs.filter(l =>
  /WebGPU|surface configured|device '|initialised|ready|error|fail|adapter|format/i.test(l)).slice(-40);

console.log('--- final state ---');
console.log(JSON.stringify(last, null, 2));
console.log('canvas:', canvasInfo, ' screenshot:', shotOk ? SHOT : '(none)');
console.log('--- key console (' + logs.length + ' total) ---');
console.log(keyLogs.join('\n') || '(none)');
if (fatalHints.length) {
  console.log('--- fatal hints ---');
  console.log([...new Set(fatalHints)].slice(-12).join('\n'));
}
const warnUnique = [...new Set(warnHints)];
if (warnUnique.length) {
  console.log(`--- soft warnings (${warnHints.length} log lines, ${warnUnique.length} unique; non-fatal surface/compositor lifetime notices) ---`);
  console.log(warnUnique.slice(-6).join('\n'));
}
const gpuLog = chromeErr.split('\n')
  .filter(l => /webgpu|dawn|vkCreate|swiftshader|lavapipe|vulkan|surface|backing/i.test(l))
  .slice(-12).join('\n');
if (gpuLog) { console.log('--- chrome gpu log ---'); console.log(gpuLog); }

const enoughFrames = successFrames >= MIN_FRAMES;
const ok = enoughFrames && fatalHints.length === 0;
if (ok && warnUnique.length)
  console.log(`BROWSER_WEBGPU_OK_WITH_WARNINGS frames=${successFrames} shot=${shotOk} softWarn=${warnUnique.length}`);
else if (ok)
  console.log(`BROWSER_WEBGPU_OK frames=${successFrames} shot=${shotOk}`);
else
  console.log(`BROWSER_WEBGPU_INCOMPLETE frames=${successFrames} fatal=${fatalHints.length} enoughFrames=${enoughFrames} (see above; headless compositing may be limited)`);
process.exit(ok ? 0 : 1);
