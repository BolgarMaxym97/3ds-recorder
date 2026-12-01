// Drives the phone page in headless Chrome (DevTools protocol) and saves the video it makes into
// build/web-result.<ext> (through tests/web/serve.py's test-only upload), for ffprobe.
// Usage: node tests/web/run.mjs <page url> [--live]   (--live: presses Start, the MediaRecorder path)
//        node tests/web/run.mjs <local page url> --file <x.r3d>   (the --local build: picks the file,
//        saves the video into build/web-result.<ext> itself; --scale 2|3, --layout auto|top|bottom|side,
//        --quality normal|high|edit|discord, --inputs, --smooth (Smooth 60; its files from <page>/smooth/ or ?smooth=) and --as-recorded pick the options; --trim A,B then cuts
//        the part from A to B seconds with the page's trim buttons and saves that video)
import { spawn } from 'node:child_process';
import { mkdtempSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const url = process.argv[2];
const live = process.argv.includes('--live');
const fileArg = process.argv.includes('--file') ? process.argv[process.argv.indexOf('--file') + 1] : null;
const trimArg = process.argv.includes('--trim') ? process.argv[process.argv.indexOf('--trim') + 1].split(',').map(Number) : null;
let trimmed = false;
const chrome = '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome';
const port = 9333;
const proc = spawn(chrome, ['--headless=new', `--remote-debugging-port=${port}`, `--user-data-dir=${mkdtempSync(join(tmpdir(), 'cdp'))}`,
  '--autoplay-policy=no-user-gesture-required', ...(process.env.NO_WEBGPU ? ['--disable-features=WebGPU', '--disable-gpu'] : ['--enable-unsafe-webgpu']), '--no-first-run', 'about:blank'], { stdio: 'ignore' });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let ws;
for (let i = 0; i < 50 && !ws; i++) {
  await sleep(200);
  try {
    const list = await (await fetch(`http://127.0.0.1:${port}/json`)).json();
    const page = list.find((t) => t.type === 'page');
    if (page) ws = new WebSocket(page.webSocketDebuggerUrl);
  } catch (e) { /* not up yet */ }
}
await new Promise((r) => ws.addEventListener('open', r));
let id = 0;
const pending = new Map();
ws.addEventListener('message', (m) => {
  const d = JSON.parse(m.data);
  if (d.id && pending.has(d.id)) { pending.get(d.id)(d); pending.delete(d.id); }
  if (d.method === 'Runtime.exceptionThrown') console.log('exception:', d.params.exceptionDetails.exception?.description || d.params.exceptionDetails.text);
  if (d.method === 'Runtime.consoleAPICalled') console.log('console:', d.params.args.map((a) => a.value ?? a.description).join(' '));
});
const send = (method, params = {}) => new Promise((r) => { const i = ++id; pending.set(i, r); ws.send(JSON.stringify({ id: i, method, params })); });
const ev = async (expr) => (await send('Runtime.evaluate', { expression: expr, awaitPromise: true, returnByValue: true })).result?.result?.value;
await send('Runtime.enable');
const shots = process.argv.includes('--shot'); // phone-sized screenshots: build/web-page-*.png
if (shots) await send('Emulation.setDeviceMetricsOverride', { width: 390, height: 844, deviceScaleFactor: 2, mobile: true });
const shot = async (tag) => {
  if (!shots) return;
  const r = await send('Page.captureScreenshot', { format: 'png', captureBeyondViewport: true });
  (await import('node:fs')).writeFileSync(join('build', `web-page-${tag}.png`), Buffer.from(r.result.data, 'base64'));
};
await send('Page.navigate', { url });
await sleep(1500);
console.log('secure context:', await ev('isSecureContext'), '| VideoEncoder:', await ev('typeof VideoEncoder'));
await shot('start');
if (fileArg) {
  const scale = process.argv.includes('--scale') ? process.argv[process.argv.indexOf('--scale') + 1] : '1';
  for (let i = 0; i < 50 && !(await ev("!!document.querySelector('#scale button.on')")); i++) await sleep(100); // the page is up
  const arg = (k, d) => (process.argv.includes(k) ? process.argv[process.argv.indexOf(k) + 1] : d);
  const picked = await ev(`document.querySelector('#scale [data-v="${scale}"]').click();
    document.querySelector('#eq [data-v="${process.argv.includes('--as-recorded') ? 0 : 1}"]').click();
    document.querySelector('#layout [data-v="${arg('--layout', 'auto')}"]').click();
    document.querySelector('#quality [data-v="${arg('--quality', 'normal')}"]').click();
    document.querySelector('#inputs [data-v="${process.argv.includes('--inputs') ? 1 : 0}"]').click();
    document.querySelector('#smooth [data-v="${process.argv.includes('--smooth') ? 1 : 0}"]').click();
    document.querySelector('#scale .on').dataset.v + 'x, eq ' + document.querySelector('#eq .on').dataset.v +
      ', ' + document.querySelector('#layout .on').dataset.v + ', ' + document.querySelector('#quality .on').dataset.v +
      ', buttons ' + document.querySelector('#inputs .on').dataset.v + ', smooth ' + document.querySelector('#smooth .on').dataset.v`);
  console.log('options:', picked);
  const doc = await send('DOM.getDocument');
  const q = await send('DOM.querySelector', { nodeId: doc.result.root.nodeId, selector: '#file' });
  await send('DOM.setFileInputFiles', { nodeId: q.result.nodeId, files: [(await import('node:path')).resolve(fileArg)] });
  await sleep(500);
}
if (live) await ev("document.getElementById('start').hidden ? 'no start button' : (document.getElementById('start').click(), 'started')").then(console.log);
const t0 = Date.now();
let last = '';
for (;;) {
  await sleep(2000);
  const st = await ev(`JSON.stringify({p1: document.getElementById('p1').textContent, s1: document.getElementById('s1x').textContent,
    p2: document.getElementById('p2').textContent, s2: document.getElementById('s2x').textContent,
    err: document.getElementById('error').hidden ? '' : document.getElementById('error').textContent,
    long: document.getElementById('long').hidden ? '' : document.getElementById('long').textContent,
    done: !document.getElementById('result').hidden})`);
  const s = JSON.parse(st);
  const line = `${((Date.now() - t0) / 1000).toFixed(0)} s: ${s.p1} | ${s.s1} | video ${s.p2} (${s.s2})` + (s.long ? ` | note: ${s.long}` : '');
  if (line !== last) console.log(line);
  if (Date.now() - t0 > 4000 && Date.now() - t0 < 6100) await shot('progress');
  last = line;
  if (s.err) { console.log('ERROR:', s.err); break; }
  if (s.done && trimArg && !trimmed) { // the part, with the page's own buttons under the video
    await shot('trim');
    console.log('trim:', await ev(`(() => { const v = document.getElementById('preview');
      if (document.getElementById('trim').hidden) return 'no trim card';
      v.currentTime = ${trimArg[0]}; document.getElementById('trimStart').click();
      v.currentTime = ${trimArg[1]}; document.getElementById('trimEnd').click();
      const r = document.getElementById('trimRange').textContent; document.getElementById('trimGo').click(); return r; })()`));
    trimmed = true;
    continue;
  }
  if (s.done && fileArg) { // no server to take it: the bytes come back through the protocol
    const got = JSON.parse(await ev(`(async () => { const a = document.getElementById('save'); const b = await (await fetch(a.href)).blob();
      const u = new Uint8Array(await b.arrayBuffer()); let s = ''; for (let i = 0; i < u.length; i += 32768) s += String.fromCharCode(...u.subarray(i, i + 32768));
      return JSON.stringify({ name: a.download, data: btoa(s) }); })()`));
    const out = join('build', 'web-result.' + got.name.split('.').pop());
    (await import('node:fs')).writeFileSync(out, Buffer.from(got.data, 'base64'));
    console.log('saved:', out, got.name, `after ${((Date.now() - t0) / 1000).toFixed(1)} s`);
    await shot('done');
    break;
  }
  if (s.done) {
    const saved = await ev(`(async () => { const a = document.getElementById('save'); const b = await (await fetch(a.href)).blob();
      const r = await fetch('/upload.' + a.download.split('.').pop(), { method: 'POST', body: b });
      return (await r.text()) + ' ' + b.size + ' ' + a.download; })()`);
    console.log('saved:', saved, `after ${((Date.now() - t0) / 1000).toFixed(1)} s`);
    await sleep(500);
    await shot('done');
    break;
  }
}
proc.kill();
process.exit(0);
