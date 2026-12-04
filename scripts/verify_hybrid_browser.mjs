// Capture the actual canvas, exercise both packaged games and fail on GPU validation errors.
// node scripts/verify_hybrid_browser.mjs BUILD_WEB/bin OUTPUT_DIR
import { createServer } from 'node:http';
import { mkdir, mkdtemp, readFile, writeFile, rm } from 'node:fs/promises';
import { spawn } from 'node:child_process';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const [build, output] = process.argv.slice(2);
if (!build || !output) throw Error('Usage: node verify_hybrid_browser.mjs BUILD_WEB/bin OUTPUT_DIR');
await mkdir(output, { recursive: true });
const types = { html: 'text/html', js: 'text/javascript', wasm: 'application/wasm', data: 'application/octet-stream' };
const server = createServer(async (req, res) => {
    const file = new URL(req.url, 'http://localhost').pathname.slice(1);
    if (!/^genesis_demo\.(html|js|wasm|data)$/.test(file)) return res.writeHead(404).end();
    try {
        const bytes = await readFile(join(build, file));
        res.writeHead(200, { 'Content-Type': types[file.split('.').at(-1)] }).end(bytes);
    } catch { res.writeHead(404).end(); }
});
await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
const url = 'http://127.0.0.1:' + server.address().port + '/genesis_demo.html';
const profile = await mkdtemp(join(tmpdir(), 'genesis-visual-'));
const chrome = spawn(process.env.CHROME || '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
    ['--headless=new', '--enable-gpu', '--no-first-run', '--disable-background-networking',
     '--disable-component-update', '--remote-debugging-pipe', '--user-data-dir=' + profile, 'about:blank'],
    { stdio: ['ignore', 'ignore', 'inherit', 'pipe', 'pipe'] });

let nextId = 1, buffer = '', lines = [];
const pending = new Map();
function send(method, params = {}, sessionId) {
    const id = nextId++;
    return new Promise((resolve, reject) => {
        const timer = setTimeout(() => { pending.delete(id); reject(Error('CDP timeout: ' + method)); }, 15000);
        pending.set(id, msg => {
            clearTimeout(timer);
            if (msg.error) reject(Error(msg.error.message)); else resolve(msg.result);
        });
        chrome.stdio[3].write(JSON.stringify({ id, method, params, sessionId }) + '\0');
    });
}
chrome.stdio[4].setEncoding('utf8');
chrome.stdio[4].on('data', chunk => {
    buffer += chunk;
    let end;
    while ((end = buffer.indexOf('\0')) >= 0) {
        const m = JSON.parse(buffer.slice(0, end));
        buffer = buffer.slice(end + 1);
        if (m.id && pending.has(m.id)) { pending.get(m.id)(m); pending.delete(m.id); }
        else if (m.method === 'Runtime.consoleAPICalled')
            lines.push(m.params.args.map(a => a.value ?? a.description ?? '').join(' '));
        else if (m.method === 'Runtime.exceptionThrown')
            lines.push('Uncaught: ' + (m.params.exceptionDetails.exception?.description ?? m.params.exceptionDetails.text));
        else if (m.method === 'Log.entryAdded' && m.params.entry.source !== 'network')
            lines.push(m.params.entry.text);
    }
});
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
const gpuError = /\[ERROR\]|uncaptured.*error|validation error|destroyed texture|invalid shader|invalid (?:render|compute)pipeline|uncaught:|device lost|aborted\(/i;
try {
    const cases = ['hybrid_rt', 'flappy_bird', 'gomoku'].map(scene => ({ scene }));
    for (const effect of ['shadows', 'ao', 'reflections', 'gi', 'denoise'])
        cases.push({ scene: 'hybrid_rt', effect });
    cases.push({ scene: 'hybrid_rt', variant: 'compare', args: ' --hybrid-compare' },
               { scene: 'hybrid_rt', variant: 'moved', args: ' --hybrid-center-x -0.7' },
               { scene: 'hybrid_rt', variant: 'editor' });
    for (const {scene, effect, variant, args = ''} of cases) {
        const stem = 'browser-' + scene + (effect ? '-without-' + effect : variant ? '-' + variant : '');
        const { targetId } = await send('Target.createTarget', { url: 'about:blank' });
        const { sessionId } = await send('Target.attachToTarget', { targetId, flatten: true });
        const call = (method, args) => send(method, args, sessionId);
        async function capture(suffix = '') {
            const { data } = await call('Page.captureScreenshot');
            await writeFile(join(output, stem + suffix + '.png'), Buffer.from(data, 'base64'));
        }
        lines = [];
        try {
            await call('Runtime.enable'); await call('Log.enable');
            await call('Emulation.setDeviceMetricsOverride', { width: 960, height: 540, deviceScaleFactor: 1, mobile: false });
            const entry = scene === 'hybrid_rt' ? '--scene hybrid_rt' : '--package /assets/packages/' + scene + '.gpkg';
            await call('Page.navigate', { url: url + '?args=' + encodeURIComponent(entry + args + (variant === 'editor' ? '' : ' --no-ui') + ' --width 960 --height 540' + (effect ? ' --disable-hybrid-effect ' + effect : '')) });
            const timeout = Date.now() + 60000;
            let frames = 0;
            while (frames < 5 && Date.now() < timeout) {
                await delay(150);
                const { result } = await call('Runtime.evaluate', { expression: 'window.__genesis?.frames || 0', returnByValue: true });
                frames = result.value;
                if (lines.some(s => gpuError.test(s))) throw Error(lines.find(s => gpuError.test(s)));
            }
            const marker = scene === 'hybrid_rt' ? 'hybrid RT scene:' : 'dynamic game package loaded: game=' + scene;
            if (frames < 5 || !lines.some(s => s.includes(marker))) throw Error('Missing frames or scene marker: ' + scene);
            await delay(500); // Allow the page loading indicator's CSS fade to finish.
            await capture();
            if (scene === 'flappy_bird') {
                const key = { key: ' ', code: 'Space', windowsVirtualKeyCode: 32, nativeVirtualKeyCode: 49 };
                await call('Input.dispatchKeyEvent', { type: 'keyDown', ...key });
                await delay(80);
                await call('Input.dispatchKeyEvent', { type: 'keyUp', ...key });
            }
            async function clickAt(x, y) {
                const click = { x, y, button: 'left', clickCount: 1 };
                await call('Input.dispatchMouseEvent', { type: 'mouseMoved', x, y });
                await call('Input.dispatchMouseEvent', { type: 'mousePressed', ...click });
                await delay(80);
                await call('Input.dispatchMouseEvent', { type: 'mouseReleased', ...click });
            }
            if (variant === 'editor') {
                // The 960x540 default layout exposes Compare raster / hybrid here.
                await clickAt(670, 111);
                await delay(550);
                await capture('-compare');
            }
            if (scene === 'gomoku') await clickAt(305, 269);
            if (scene !== 'hybrid_rt') { await delay(550); await capture('-play'); }
            if (scene === 'gomoku') {
                await clickAt(745, 451);
                await delay(200);
                await capture('-restart');
            }
            if (lines.some(s => gpuError.test(s))) throw Error(lines.find(s => gpuError.test(s)));
            console.log(stem, frames, 'frames;', marker);
        } finally {
            await writeFile(join(output, stem + '.log'), lines.join('\n') + '\n');
            await send('Target.closeTarget', { targetId });
        }
    }
} finally {
    chrome.kill();
    server.close();
    await new Promise(resolve => chrome.exitCode !== null || chrome.signalCode ? resolve() : chrome.once('exit', resolve));
    await rm(profile, { recursive: true, force: true, maxRetries: 3 });
}
