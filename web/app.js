/*
 * The phone page for one recording (?f=<name>). The console makes an MP4 of it (app/source/prepare.c):
 * the page shows how far that is, downloads the MP4 in pieces and offers it to save. Where the console
 * could not make one, the page downloads the recording itself, turns it into a video in the browser
 * and offers that:
 *   fast  WebCodecs H.264 + AAC (Opus where the browser has no AAC encoder: Firefox) -> MP4 (mp4-muxer):
 *         Safari and every browser on iOS, also on http
 *   live  MediaRecorder on a canvas + Web Audio, in real time (Chromium and Firefox give WebCodecs
 *         only to https pages; the console serves http): MP4 where the browser writes it, else WebM
 *   none  only the original .r3d
 * The download runs ahead of the conversion; both pause for each other, so memory stays small.
 *
 * Local mode (<html data-mode="local">, the GitHub Pages build of tools/build-web.py --local): no
 * console. A .r3d from the SD card is dropped on the page or picked, read from the disk instead of
 * downloaded and turned into a video the same way. The file never leaves the computer. Two options
 * there, for editing: the size (1x, or 2x / 3x with sharp pixels: players smooth a small video
 * when they stretch it) and the sound as recorded (no treble cut). The live way stays 1x.
 */
(function () {
  'use strict';

  const $ = (id) => document.getElementById(id);
  const { setLang, browserLang, t } = R3DText;                       // web/i18n.js
  const { Download, FileSource } = R3DDownload;                      // web/download.js
  const { viewFor, bitrateFor, discordRate, QUALITY, DISCORD_BYTES, DISCORD_MIN, fastSupport, fastConvert, liveType,
    liveConvert } = R3DEncode;                                       // web/encode.js

  const BIG_MP4 = 150 << 20;    // larger MP4s are not put together in the page (phone memory)
  const WIFI_KBS = 420;         // for the first estimate (O3DS measured 350-490 KB/s)
  const ua = navigator.userAgent;
  const isIOS = /iPad|iPhone|iPod/.test(ua) || (navigator.platform === 'MacIntel' && navigator.maxTouchPoints > 1);
  const isAndroid = /Android/.test(ua);
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  const LOCAL = document.documentElement.dataset.mode === 'local';

  // the QR code names the recording (f) and holds the key (k) the console wants for everything but
  // this page: no one else on the Wi-Fi reads the recording or the logs. A new key each time the
  // transfer screen opens, so an old tab gets 403: "pick it on the console again".
  let name = new URLSearchParams(location.search).get('f');
  const KEY = new URLSearchParams(location.search).get('k') || '';
  const keyed = (u) => u + (u.includes('?') ? '&' : '?') + 'k=' + encodeURIComponent(KEY);
  let info = null;
  let localFile = null; // local mode: the File being converted
  const opts = { scale: 1, eq: true, layout: 'auto', quality: 'normal', inputs: false, smooth: false, mic: R3D.VOICE.MIC_PCT, game: R3D.VOICE.GAME_PCT, clean: true }; // local mode: size, sound, screens, purpose, buttons, the voice (remembered in the browser)
  let trim = null; // local mode: { from, to } in seconds of the recording, the part being made (not remembered)
  let lastFast = false; // the video on the page was made the fast way (a part of it can be cut)
  // Smooth 60's runtime and network (web/smooth.js): beside the page on GitHub Pages; the console's
  // phone page loads them from there (it has no room for ~33 MB). ?smooth=<url>: another place (tests).
  // (only on this page's own origin: a script is loaded from there)
  const SMOOTH_BASE = (() => {
    const own = LOCAL ? new URL('smooth/', location.href).href : 'https://bolgarmaxym97.github.io/3ds-recorder/smooth/';
    const asked = new URLSearchParams(location.search).get('smooth');
    try {
      const u = asked && new URL(asked, location.href);
      return u && u.origin === location.origin ? u.href : own;
    } catch (e) { return own; }
  })();
  let custom = LOCAL;   // the page's options apply (a computer; on the phone: "Need another version?")
  const made = [];      // the videos made on this page: [{ label, href, fname, size }]


  // One line into the console's app.log: what the phone did, so a test far away needs no
  // questions afterwards (the "Log for the developer" file has it). Never fails the page.
  let reports = 0;
  function report(msg) {
    if (LOCAL || ++reports > 200) return; // local: no console to tell
    try {
      fetch(keyed('/api/log?m=' + encodeURIComponent(String(msg).replace(/[?&]k=[^&\s]*/g, '').slice(0, 300))), { cache: 'no-store' }).catch(() => {});
    } catch (e) { /* no fetch */ }
  }
  const why = (e) => (e && (e.name ? e.name + ': ' : '') + (e.message || '')) || String(e);

  // The console serves 8 connections; with all of them taken (a reloaded page whose old pieces still
  // hold theirs, until the console drops them after 5 s) it answers 503 + Retry-After: wait, ask again,
  // not "the connection was lost" (iPhone, 2026-12-10: four error screens in a row). Other answers as they are.
  const BUSY_TRIES = 15;
  async function fetchBusy(url, init) {
    for (let i = 1; ; i++) {
      const r = await fetch(url, init);
      if (r.status !== 503 || i >= BUSY_TRIES) return r;
      if (i === 1) report('console busy (503): waiting');
      try { if (r.body && r.body.cancel) await r.body.cancel(); } catch (e) { /* already closed */ }
      await sleep(1000 * Math.min(Number(r.headers.get('Retry-After')) || 1, 5));
    }
  }
  R3DDownload.setLog(report);   // a download's retries go into app.log too
  // (Firefox on iPhone puts a script of its own into every page and its errors land here: not ours)
  window.addEventListener('error', (e) => {
    if (/__firefox__/.test(String(e.message))) return;
    report('js error: ' + e.message + ' (' + (e.filename || '').split('/').pop() + ':' + e.lineno + ')');
  });
  // where a rejection came from: "Error: Na" alone (Chrome on iPhone, 2026-11-23) told nothing
  const at = (e) => {
    const line = e && typeof e.stack === 'string' ? e.stack.split('\n').find((l) => /\d+:\d+/.test(l)) : '';
    return line ? ' @ ' + line.trim().split('/').pop() : '';
  };
  window.addEventListener('unhandledrejection', (e) => report('js promise: ' + why(e.reason) + at(e.reason)));
  document.addEventListener('visibilitychange', () => report('page ' + document.visibilityState));

  /* ------------------------------------------------------------ UI */

  function clock(sec) {
    sec = Math.max(0, Math.round(sec));
    const h = Math.floor(sec / 3600), m = Math.floor(sec / 60) % 60, s = sec % 60;
    return (h ? h + ':' + String(m).padStart(2, '0') : String(m).padStart(2, '0')) + ':' + String(s).padStart(2, '0');
  }
  function mb(bytes) {
    return bytes >= 1 << 30 ? (bytes / (1 << 30)).toLocaleString(R3DText.locale(), { minimumFractionDigits: 1, maximumFractionDigits: 1 }) + ' ' + t('gb')
      : bytes < 10 << 20 ? (bytes / (1 << 20)).toLocaleString(R3DText.locale(), { minimumFractionDigits: 1, maximumFractionDigits: 1 }) + ' ' + t('mb')
      : Math.round(bytes / (1 << 20)) + ' ' + t('mb');
  }
  function duration(sec) { return sec >= 90 ? '≈ ' + Math.round(sec / 60) + ' ' + t('min') : '≈ ' + Math.round(sec) + ' ' + t('sec'); }
  function when(n) { // yyyymmdd_hhmmss.r3d
    const m = /^(\d{4})(\d{2})(\d{2})_(\d{2})(\d{2})/.exec(n || '');
    if (!m) return n || '';
    const d = new Date(+m[1], m[2] - 1, +m[3], +m[4], +m[5]);
    return d.toLocaleDateString(R3DText.locale(), { day: 'numeric', month: 'long', year: 'numeric' }) +
      ' · ' + m[4] + ':' + m[5];
  }
  function step(i, state, pct, text, extra) {
    const el = $('s' + i);
    el.classList.toggle('on', state === 'on');
    el.classList.toggle('done', state === 'done');
    if (pct !== undefined && $('b' + i)) $('b' + i).style.width = Math.min(100, pct) + '%';
    if (text !== undefined && $('p' + i)) $('p' + i).textContent = text;
    if (extra !== undefined) $('s' + i + 'x').textContent = extra;
  }
  function show(id, text) { const el = $(id); if (text !== undefined) el.textContent = text; el.hidden = false; }
  function fail(text, retry) {
    report('error shown: ' + text.slice(0, 80));
    show('error', text);
    if (retry) {
      const b = $('retry');
      b.textContent = t('retry');
      b.hidden = false;
      b.onclick = () => { b.hidden = true; $('error').hidden = true; retry(); };
    }
  }

  /* ------------------------------------------------------------ flow */

  // mode: { fast, label, make(hdr, onTime, conv), inputs (draw the buttons), trim ({ from, to } s, fast only) }
  // A replay clip the console has not compacted yet ("clip" in /api/rec): its .r3d is not sent before
  // (server.c); the console copies this clip first, the page asks every 1.5 s. info is then the .r3d's.
  async function clipReady() {
    if (LOCAL || !info.clip) return;
    report('the replay clip is being compacted on the console: waiting for its .r3d');
    const since = performance.now();
    let fails = 0;
    while (info.clip) {
      step(1, 'on', 0, t('waiting'), fails >= 2 ? t('reconnect') : t('clipWait'));
      await sleep(1500);
      if (performance.now() - since > 10 * 60 * 1000) { // (the copy could not be made: a full card)
        const e = new Error('clip not compacted in 10 min'); e.timeout = true; throw e;
      }
      try {
        const st = await recStatus();
        if (st.name !== name) { const e = new Error('another recording'); e.notFound = true; throw e; }
        info = st;
        fails = 0;
      } catch (e) {
        if (e.notFound) throw e;
        fails++;
      }
    }
    report(`clip compacted after ${Math.round((performance.now() - since) / 1000)} s: ${info.size} B`);
    if ($('size')) $('size').textContent = mb(info.size);
  }

  async function run(mode) {
    try { await clipReady(); } catch (e) {
      report(why(e));
      if (e.timeout) fail(t('lost'), () => run(mode)); else fail(t('notFound'));
      return;
    }
    const url = keyed('/rec/' + encodeURIComponent(name));
    let enc = null, hdr = null, firstErr = null, pipe = null;
    // a part (trim): the frames before it are decoded but not made, the video starts at its start; the
    // reading stops after its end. The sound by its samples (the decoder places them from time 0).
    const cut = mode.fast && mode.trim ? { from: mode.trim.from * 1e6, to: mode.trim.to * 1e6 } : null;
    let firstIndex = -1, aPos = 0;
    const conv = new R3D.Converter({
      // the encoder at once: the first piece's frames and sound (~1 s) were decoded before it existed and lost
      onHeader: (h) => { hdr = h; ensureEnc(); },
      onFrame: (rgba, i, pic, timeUs) => {
        if (!enc) return;
        const at = timeUs === undefined ? (i * 1e6) / hdr.rate : timeUs;
        if (cut) {
          if (at < cut.from) return;
          if (at >= cut.to) { conv.done = true; return; }
          if (firstIndex < 0) firstIndex = i;
        }
        (pipe || enc).frame(rgba, cut ? i - firstIndex : i, pic, cut && timeUs !== undefined ? timeUs - cut.from : timeUs, at);
        if (mode.fast && i % 15 === 0) { // live mode reports its own clock
          const sec = (at - (cut ? cut.from : 0)) / 1e6;
          step(2, 'on', totalSec ? (sec / totalSec) * 100 : 0, clock(sec));
        }
      },
      onAudio: (s) => {
        if (!enc) return;
        if (cut) {
          const hz = hdr.audioRate / 1000, n = s.length / 2;
          const a = Math.max(0, Math.round((cut.from / 1e6) * hz) - aPos), b = Math.min(n, Math.round((cut.to / 1e6) * hz) - aPos);
          aPos += n;
          if (b <= a) return;
          s = s.subarray(a * 2, b * 2);
        }
        enc.audio(s);
      },
    }, { vfr: !!mode.fast, eq: !LOCAL || opts.eq, inputs: !!mode.inputs, // the fast way stamps frames itself; the live one draws on its own clock
      endUs: info.closed && info.ms ? info.ms * 1000 : 0, // a closed recording's length: a damaged time past it is not believed
      ...(custom ? { mic: opts.mic, game: opts.game, clean: opts.clean } : info.voice || {}) }); // the voice: as the console's settings unless asked
    const totalSec = cut ? (cut.to - cut.from) / 1e6 : info.ms / 1000;
    step(1, 'on', 0, '0%');
    step(2, 'on', 0, '', mode.label);
    const onTime = (sec, paused) => {
      step(2, 'on', totalSec ? (sec / totalSec) * 100 : 0, clock(sec), paused ? (document.hidden ? t('hidden') : t('paused')) : mode.label);
    };
    let dlDone = false;
    const ensureEnc = () => {
      if (enc || !hdr) return;
      if (mode.inputs && !hdr.inputs) show('long', t('noInputs'));
      enc = mode.make(hdr, onTime, conv);
      if (mode.smooth) pipe = R3DSmooth.pipeline(mode.smooth, hdr, enc.frame); // Smooth 60: frames made between them
    };
    const stash = []; // live: downloaded, not decoded yet
    const feed = mode.fast
      ? async (piece) => {
        try {
          conv.push(piece);
          ensureEnc();
          if (pipe) await pipe.drain(enc.wait);
          if (enc) await enc.wait();
        } catch (e) { firstErr = firstErr || e; }
      }
      : async (piece) => { // a fast link fills it faster than real time: keep it bounded
        while (!firstErr && stash.reduce((n, p) => n + p.length, 0) > (16 << 20)) await sleep(100);
        stash.push(piece);
      };
    const pump = mode.fast ? Promise.resolve() : (async () => {
      for (;;) {
        if (firstErr) return;
        if (stash.length && (!enc || enc.hungry())) {
          try {
            conv.push(stash.shift());
            ensureEnc();
          } catch (e) { firstErr = firstErr || e; }
          continue;
        }
        if (dlDone && !stash.length) return;
        await sleep(20);
      }
    })();
    const progress = (g, size, rate) => {
      const left = rate ? (size - g) / rate : 0;
      step(1, g >= size ? 'done' : 'on', (g / size) * 100, Math.floor((g / size) * 100) + '%',
        `${mb(g)} / ${mb(size)} · ${(rate / 1048576).toFixed(2)} ${t('mbs')}` + (g < size ? ' · ' + t('left', duration(left)) : ''));
    };
    const dl = LOCAL ? new FileSource(localFile, feed, progress, () => conv.done) : new Download(url, info.size, feed, progress);
    const go = async () => {
      try {
        await dl.run();
      } catch (e) {
        report('r3d download failed: ' + why(e));
        if (LOCAL) fail(t('readErr', why(e)));
        else fail(e.notFound ? t('notFound') : t('lost'), e.notFound ? null : go);
        return;
      }
      report(`r3d downloaded: ${dl.got} B in ${((performance.now() - dl.t0) / 1000).toFixed(1)} s`);
      dlDone = true;
      step(1, 'done', 100, t('ready'));
      try {
        await pump;
        if (firstErr) throw firstErr;
        conv.finish();
        if (conv.damaged) report(`${conv.damaged} records at a time that cannot be (damaged), kept at the time before`);
        if (!enc) throw new Error('no video');
        if (pipe) {
          const r = await pipe.finish(enc.wait);
          report(`smooth 60: ${r.made} frames made, ${r.frames} in all, ${r.held} pauses held, ${r.cuts} scene cuts` +
            (r.broken ? `, stopped half way: ${r.broken}` : ''));
          if (mode.smooth.release) mode.smooth.release();
        }
        const blob = await enc.finish();
        // Discord: still too big (the encoder kept over its rate): once more, the rate cut by as much
        if (mode.fit && blob.size > mode.fit.bytes && !mode.fit.again) {
          report(`discord: ${blob.size} B over ${mode.fit.bytes}, again at a lower rate`);
          mode.fit.again = true;
          mode.fit.bitrate = Math.max(DISCORD_MIN, Math.floor(mode.fit.bitrate * (mode.fit.bytes / blob.size) * 0.9));
          run(mode);
          return;
        }
        step(2, 'done', 100, t('ready'), mode.label);
        lastFast = !!mode.fast;
        offer(blob);
      } catch (e) {
        let more = '';
        try { if (enc && enc.info) more = ' | ' + enc.info(); } catch (x) { /* the encoder is gone */ }
        report('browser video failed: ' + why(e) + more + (navigator.deviceMemory ? ` | mem ${navigator.deviceMemory} GB` : ''));
        fail(t(LOCAL ? 'failedLocal' : 'failed', e && e.message ? e.message : e));
      }
    };
    go();
  }

  function offer(blob) {
    step(3, 'on');
    const ext = blob.type.indexOf('webm') >= 0 ? 'webm' : 'mp4';
    const href = URL.createObjectURL(blob);
    const m = /^(\d{4})(\d{2})(\d{2})_(\d{2})(\d{2})(\d{2})/.exec(name) || [];
    const fname = m[0] ? `3DS ${m[1]}-${m[2]}-${m[3]} ${m[4]}-${m[5]}-${m[6]}.${ext}` : `${name.replace(/\.[^.]*$/, '')}.${ext}`;
    $('preview').src = href;
    const save = $('save');
    save.href = href;
    save.download = fname;
    save.textContent = t('save') + ' · ' + mb(blob.size);
    $('howto').textContent = (isIOS ? t('howIos') : isAndroid ? t('howAndroid') : t('howOther')) + (ext === 'webm' ? ' ' + t('webm') : '');
    $('keep').hidden = true;
    $('result').hidden = false;
    document.querySelectorAll('#result .share').forEach((b) => b.remove()); // from the video made before (a part)
    $('trim').hidden = !(custom && lastFast);
    if (custom && lastFast) trimSetup();
    const purpose = custom ? t({ high: 'qHigh', edit: 'qEdit', discord: 'qDiscord' }[opts.quality] || 'qNormal') + (opts.scale > 1 ? ' · ' + opts.scale + '×' : '') : t('consoleMp4');
    made.push({ label: purpose + (trim ? ' · ' + t('trimLabel', clock(trim.from), clock(trim.to)) : ''), href, fname, size: blob.size });
    if (made.length > 1) {
      const list = $('madeList');
      list.textContent = '';
      for (const v of made) {
        const a = document.createElement('a');
        a.href = v.href;
        a.download = v.fname;
        a.textContent = v.label + ' ';
        const sz = document.createElement('span');
        sz.textContent = mb(v.size);
        a.append(sz);
        list.append(a);
      }
      $('made').hidden = false;
    }
    if (!LOCAL) { $('made').after($('versions')); $('versions').querySelector('small').textContent = t('anotherHint'); versionsSetup(); }
    report(`offer ${fname}: ${blob.type} ${blob.size} B, share ${!!navigator.canShare}`);
    // Web Share with files exists only on https pages; offer it where it does
    const file = typeof File !== 'undefined' ? new File([blob], fname, { type: blob.type }) : null;
    if (file && navigator.canShare && navigator.canShare({ files: [file] })) {
      const b = document.createElement('button');
      b.className = 'secondary share';
      b.textContent = t('share');
      b.onclick = () => navigator.share({ files: [file] }).then(() => report('shared'), (e) => report('share: ' + why(e)));
      save.after(b);
    }
    save.addEventListener('click', () => { report('save tapped'); step(3, 'done'); });
    if (LOCAL) $('again').hidden = false;
  }

  // On the phone, under the console's MP4: the computer page's purposes and options, made here from
  // the .r3d (the browser's encoder; over the console's Wi-Fi Android browsers have none: 1× in real time)
  let versionsReady = false;
  function versionsSetup() {
    $('versions').hidden = false;
    $('toPc').textContent = t('toPc');
    $('toPc').hidden = false;
    if (versionsReady) return;
    versionsReady = true;
    const optsCard = $('pick').querySelector('.opts');
    $('versionOpts').append(optsCard);
    localOptions();
    if (typeof VideoEncoder === 'undefined') { // no fast encoder: nothing bigger than 1×
      for (const v of ['high', 'edit', 'discord']) { const b = $('quality').querySelector(`[data-v="${v}"]`); if (b) b.disabled = true; }
      $('scale').querySelectorAll('button').forEach((b) => { b.disabled = b.dataset.v !== '1'; });
      // the live way draws the recording as it is (layout auto) with the console page's sound
      $('layout').querySelectorAll('button').forEach((b) => { b.disabled = b.dataset.v !== 'auto'; });
      $('eq').querySelectorAll('button').forEach((b) => { b.disabled = true; });
      if (opts.quality !== 'normal') opts.quality = 'normal';
      opts.scale = 1;
      opts.layout = 'auto';
      for (const [id, v] of [['scale', 1], ['layout', 'auto'], ['quality', 'normal']]) // (what will be made)
        $(id).querySelectorAll('button').forEach((b) => b.classList.toggle('on', b.dataset.v === String(v)));
      opts.smooth = false; // Smooth 60 needs the fast encoder
      $('smooth').closest('.opt').hidden = true;
      $('pcOnly').hidden = false;
      for (const id of ['scale', 'layout', 'quality', 'eq']) {
        const group = $(id);
        group.setAttribute('aria-describedby', 'pcOnly');
        group.addEventListener('pointerdown', (e) => {
          if (!e.target.closest('button:disabled')) return;
          const tip = $('pcOnly');
          tip.scrollIntoView({ block: 'nearest' });
          if (tip.animate && !matchMedia('(prefers-reduced-motion: reduce)').matches)
            tip.animate([{ opacity: .45 }, { opacity: 1 }], 350);
        });
      }
    }
    // a 60 fps recording (New 3DS) has nothing to fill in: Smooth 60 would load ~33 MB for nothing
    if ((info.fps || 30) >= 60) $('smooth').closest('.opt').hidden = true;
    $('makeVersion').onclick = () => {
      job++; // the console's MP4 is not waited for any more (it is still made there, for later)
      if (consoleDl) { consoleDl.error = new Error('another version'); consoleDl = null; }
      custom = true;
      trim = null;
      report(`another version: ${opts.quality} ${opts.scale}x ${opts.layout} buttons ${opts.inputs} voice ${opts.mic}/${opts.game}/${opts.clean}`);
      $('versions').hidden = true;
      $('result').hidden = true;
      $('long').hidden = true;
      $('steps').hidden = false;
      $('s1').querySelector('b').textContent = t('s1'); // the .r3d from the console, then the video here
      $('s2').querySelector('b').textContent = t('s2');
      browserVideo();
    };
  }

  async function main() {
    if (LOCAL) { localMain(); return; }
    document.querySelectorAll('[data-t]').forEach((el) => { el.textContent = t(el.dataset.t); });
    report(`open ${name} | ${ua} | screen ${screen.width}x${screen.height}@${devicePixelRatio} | ${navigator.language}` +
      ` | mem ${navigator.deviceMemory || '?'} GB | secure ${window.isSecureContext} | VideoEncoder ${typeof VideoEncoder}` +
      ` | MediaRecorder ${typeof MediaRecorder}`);
    try {
      const r = await fetchBusy(keyed('/api/rec'), { cache: 'no-store' });
      if (r.status === 403) { report('no key or an old one: 403'); fail(t('notFound')); return; }
      info = await r.json();
    } catch (e) { fail(t('lost'), main); return; }
    if (!name) name = info.name;
    if (!name) { fail(t('noFile')); return; }
    report(`rec ${info.name} ${info.size} B ${info.ms} ms ok ${info.ok} closed ${info.closed} | prep ${info.prep} ${info.prepPct} mp4 ${info.mp4}`);
    setLang(info.lang); // the console's language
    document.querySelectorAll('[data-t]').forEach((el) => { el.textContent = t(el.dataset.t); });
    if (info.name !== name || !info.ok) {
      // A share can change while the page is open. Never silently
      // download a different recording from an old link.
      fail(t('notFound'), main);
      return;
    }
    $('console').textContent = info.console || '';
    if (info.kind === 'shot') { shotMain(); return; }
    $('steps').hidden = false; // (hidden until the page knows it is a recording, not a screenshot)
    $('when').textContent = when(name);
    $('fname').textContent = name;
    $('len').textContent = clock(info.ms / 1000);
    const raw = $('raw');
    raw.href = keyed('/rec/' + encodeURIComponent(name));
    raw.download = name;
    raw.textContent = t('raw');
    raw.hidden = !!info.clip; // shown once the console has made the clip a .r3d (clipReady)
    $('sd').textContent = t('sd');
    $('diag').href = keyed('/log.txt');
    $('diag').addEventListener('click', () => report('diagnostics file saved'));
    step(3, '');
    if (info.prep && info.prep !== 'failed') {
      // the other versions are offered now: picked before the console's MP4 is there, nothing is made twice
      $('steps').after($('versions'));
      versionsSetup();
      $('versions').querySelector('small').textContent = t('anotherNow');
      consoleVideo();
    } else browserVideo();
  }

  /* ------------------------------------------------------------ a screenshot (2.1) */

  // The console offers a screenshot instead of a recording (/api/rec "kind":"shot"): its BMP files
  // (/shot/0, and /shot/1 for Rosalina's bottom screen), shown and saved as one PNG made here.
  function shotStamp(n) { // Rosalina's 2026-11-30_18-05-09.412 as ours, 20261130_180509
    const m = /^(\d{4})-(\d{2})-(\d{2})_(\d{2})-(\d{2})-(\d{2})/.exec(n || '');
    return m ? `${m[1]}${m[2]}${m[3]}_${m[4]}${m[5]}${m[6]}` : n;
  }
  function loadImage(url) {
    return new Promise((ok, no) => { const im = new Image(); im.onload = () => ok(im); im.onerror = () => no(new Error('image')); im.src = url; });
  }
  async function shotMain() {
    for (const id of ['stats', 'versions', 'toPc', 'preview', 'sd', 's2', 's3']) $(id).hidden = true;
    $('steps').hidden = false; // one step: the download, with its bar
    step(1, 'on', 0, '0%');
    const stamp = shotStamp(name);
    $('when').textContent = when(stamp);
    $('fname').textContent = name;
    report(`screenshot ${name}: ${info.files} file(s), ${info.size + info.size1} B`);
    try {
      const pics = [];
      const total = (info.size || 0) + (info.size1 || 0);
      let got = 0;
      for (let i = 0; i < info.files; i++) {
        const r = await fetchBusy(keyed('/shot/' + i), { cache: 'no-store' });
        if (!r.ok) throw new Error('HTTP ' + r.status);
        const parts = [];
        if (r.body && r.body.getReader) { // the bar moves as the bytes come (the console's Wi-Fi is slow)
          const rd = r.body.getReader();
          for (;;) {
            const { done, value } = await rd.read();
            if (done) break;
            parts.push(value);
            got += value.length;
            if (total) step(1, 'on', got * 100 / total, Math.floor(got * 100 / total) + '%');
          }
        } else parts.push(new Uint8Array(await r.arrayBuffer()));
        pics.push(await loadImage(URL.createObjectURL(new Blob(parts, { type: 'image/bmp' }))));
      }
      step(1, 'done', 100, t('ready'));
      // one picture: the top screen over the bottom one, centred (as the recorder's own), 3x with
      // sharp pixels: a phone's gallery blurs the console's 400x240 when it zooms (the BMP stays 1x)
      const S = 3;
      const c = document.createElement('canvas');
      const two = pics.length > 1;
      const w = Math.max(...pics.map((p) => p.naturalWidth));
      c.width = w * S;
      c.height = pics.reduce((h, p) => h + p.naturalHeight, 0) * S;
      const g = c.getContext('2d');
      g.imageSmoothingEnabled = false;
      g.fillStyle = '#000';
      g.fillRect(0, 0, c.width, c.height);
      let y = 0;
      for (const p of pics) { g.drawImage(p, (w - p.naturalWidth) / 2 * S, y * S, p.naturalWidth * S, p.naturalHeight * S); y += p.naturalHeight; }
      const blob = await new Promise((ok) => c.toBlob(ok, 'image/png'));
      if (!blob) throw new Error('png');
      offerShot(blob, stamp, two);
    } catch (e) {
      report('screenshot failed: ' + why(e));
      fail(t('lost'), main);
    }
  }
  function offerShot(blob, stamp, two) {
    const href = URL.createObjectURL(blob);
    const m = /^(\d{4})(\d{2})(\d{2})_(\d{2})(\d{2})(\d{2})/.exec(stamp) || [];
    const fname = m[0] ? `3DS ${m[1]}-${m[2]}-${m[3]} ${m[4]}-${m[5]}-${m[6]}.png` : 'screenshot.png';
    let img = $('shotImg');
    if (!img) {
      img = document.createElement('img');
      img.id = 'shotImg';
      img.style.cssText = 'width:100%;image-rendering:pixelated;border-radius:12px;background:#000;display:block';
      $('preview').before(img);
    }
    img.src = href;
    img.alt = fname;
    const save = $('save');
    save.href = href;
    save.download = fname;
    save.textContent = t('saveImg') + ' · ' + mb(blob.size);
    $('howto').textContent = isIOS ? t('shotIos') : isAndroid ? t('shotAndroid') : t('shotOther');
    $('result').hidden = false;
    const raw = $('raw');
    raw.href = keyed('/shot/0');
    raw.download = fname.replace(/\.png$/, two ? ' top.bmp' : '.bmp'); // (Rosalina's two: the top one)
    raw.textContent = t('rawBmp');
    const file = typeof File !== 'undefined' ? new File([blob], fname, { type: 'image/png' }) : null;
    if (file && navigator.canShare && navigator.canShare({ files: [file] })) {
      const b = document.createElement('button');
      b.className = 'secondary share';
      b.textContent = t('share');
      b.onclick = () => navigator.share({ files: [file] }).then(() => report('shared'), (e) => report('share: ' + why(e)));
      save.after(b);
    }
    save.addEventListener('click', () => report('screenshot saved'));
    report(`offer ${fname}: ${blob.size} B`);
  }

  /* ------------------------------------------------------------ local mode: a file on the computer */

  function localMain() {
    setLang(browserLang());
    document.querySelectorAll('[data-t]').forEach((el) => { el.textContent = t(el.dataset.t); });
    for (const id of ['card', 'steps', 'raw', 'sd', 'diag']) $(id).hidden = true;
    $('s1').querySelector('b').textContent = t('read');
    $('pick').hidden = false;
    localOptions();
    const drop = $('drop'), input = $('file');
    input.addEventListener('change', () => { if (input.files[0]) openLocal(input.files[0]); });
    drop.addEventListener('dragover', (e) => { e.preventDefault(); drop.classList.add('over'); });
    drop.addEventListener('dragleave', () => drop.classList.remove('over'));
    drop.addEventListener('drop', (e) => {
      e.preventDefault();
      drop.classList.remove('over');
      if (e.dataTransfer.files[0]) openLocal(e.dataTransfer.files[0]);
    });
  }

  // The two segmented choices; remembered per browser (storage may be off: then the defaults)
  function localOptions() {
    try { Object.assign(opts, JSON.parse(localStorage.getItem('r3d-opts') || '{}')); } catch (e) { /* defaults */ }
    if (![1, 2, 3].includes(opts.scale)) opts.scale = 1;
    const seg = (id, get, set) => {
      const btns = [...$(id).querySelectorAll('button')];
      const mark = () => btns.forEach((b) => b.classList.toggle('on', b.dataset.v === String(get())));
      btns.forEach((b) => b.addEventListener('click', () => {
        set(b.dataset.v);
        mark();
        try { localStorage.setItem('r3d-opts', JSON.stringify(opts)); } catch (e) { /* not kept */ }
      }));
      mark();
    };
    seg('scale', () => opts.scale, (v) => { opts.scale = Number(v); });
    seg('eq', () => (opts.eq ? 1 : 0), (v) => { opts.eq = v === '1'; });
    if (!['auto', 'top', 'bottom', 'side'].includes(opts.layout)) opts.layout = 'auto';
    if (!(opts.quality in QUALITY)) opts.quality = 'normal';
    seg('layout', () => opts.layout, (v) => { opts.layout = v; });
    const SPEC = { normal: '1× · 400×480', high: '3× · 1200×1440', edit: '2× · 800×960', discord: '1× · < 10 MB' };
    const SCALE_FOR = { normal: 1, high: 3, edit: 2, discord: 1 };
    document.querySelectorAll('.spec').forEach((el) => { el.textContent = SPEC[el.dataset.spec] || ''; });
    seg('quality', () => opts.quality, (v) => {
      opts.quality = v;
      opts.scale = SCALE_FOR[v] || 1; // a purpose sets the size it is for; the size can still be changed after
      $('scale').querySelectorAll('button').forEach((b) => b.classList.toggle('on', b.dataset.v === String(opts.scale)));
    });
    opts.inputs = opts.inputs === true;
    seg('inputs', () => (opts.inputs ? 1 : 0), (v) => { opts.inputs = v === '1'; });
    // the voice (recordings made with the microphone on): volumes in percent, the noise filter
    if (![0, 50, 100, 150, 200].includes(opts.mic)) opts.mic = R3D.VOICE.MIC_PCT;   // 0: the voice left out
    if (![0, 10, 20, 50, 100].includes(opts.game)) opts.game = R3D.VOICE.GAME_PCT;
    opts.clean = opts.clean !== false;
    const voiceRows = () => ['gameRow', 'cleanRow'].forEach((id) => $(id).classList.toggle('off', opts.mic === 0)); // nothing to mix without the voice
    seg('mic', () => opts.mic, (v) => { opts.mic = Number(v); voiceRows(); });
    voiceRows();
    seg('game', () => opts.game, (v) => { opts.game = Number(v); });
    seg('clean', () => (opts.clean ? 1 : 0), (v) => { opts.clean = v === '1'; });
    opts.smooth = opts.smooth === true;
    if (typeof R3DSmooth === 'undefined') $('smooth').closest('.opt').hidden = true;
    seg('smooth', () => (opts.smooth ? 1 : 0), (v) => { opts.smooth = v === '1'; });
  }

  // Cutting a part of the video made from a file: play it, mark the start and the end, make it again
  // from the recording (the times are the recording's: the video on the page may be a part already)
  function trimSetup() {
    const v = $('preview'), base = trim ? trim.from : 0;
    let a = trim ? trim.from : 0, b = trim ? trim.to : 0;
    const show = () => {
      const end = b || base + (v.duration || 0);
      $('trimRange').textContent = clock(a) + ' – ' + clock(end);
      $('trimGo').disabled = !(end > a + 0.2) || (trim && a === trim.from && end === trim.to);
    };
    v.onloadedmetadata = show;
    $('trimStart').onclick = () => { a = base + v.currentTime; if (b && b <= a) b = 0; show(); };
    $('trimEnd').onclick = () => { const e = base + v.currentTime; if (e > a + 0.2) b = e; show(); };
    $('trimGo').onclick = () => {
      trim = { from: a, to: b || base + v.duration };
      report(`trim ${trim.from.toFixed(2)}-${trim.to.toFixed(2)} s`);
      $('result').hidden = true;
      $('again').hidden = true;
      $('long').hidden = true;
      if (!made.some((m) => m.href === v.src)) URL.revokeObjectURL(v.src); // (the list of versions keeps its links)
      browserVideo();
    };
    show();
  }

  async function openLocal(file) {
    $('error').hidden = true;
    let hdr = null;
    try { // the header (32 bytes) through the decoder itself: it knows every version
      const head = new Uint8Array(await file.slice(0, 32).arrayBuffer());
      if (head.length >= 4 && new DataView(head.buffer).getUint32(0, true) === 0x52443352) { fail(t('rpl')); return; } // R3DR
      new R3D.Converter({ onHeader: (h) => { hdr = h; } }).push(head);
    } catch (e) { /* not a .r3d */ }
    if (!hdr) { fail(t('notR3d')); return; }
    localFile = file;
    name = file.name;
    info = { name, size: file.size, ms: 0, both: hdr.both, bottomOnly: hdr.bottomOnly, fps: hdr.fps, audio: hdr.audio, inputs: hdr.inputs };
    trim = null;
    $('pick').hidden = true;
    $('card').hidden = false;
    $('steps').hidden = false;
    $('when').textContent = when(name);
    $('fname').textContent = name + ' · ' + mb(file.size);
    // the length from the end record (or the last record's time): a progress bar, and the Discord size
    try {
      const read = async (o, n) => new Uint8Array(await file.slice(o, o + n).arrayBuffer());
      info.closed = (await R3D.probeEnd(file.size, read)) > 0;
      info.ms = Math.round((await R3D.probeLength(file.size, read)) / 1000);
    } catch (e) { info.ms = 0; }
    $('stats').hidden = true;
    if (info.ms) $('fname').textContent += ' · ' + clock(info.ms / 1000);
    $('b2').parentNode.hidden = !info.ms; // without the length, step 2 shows the video's time without a bar
    browserVideo();
  }

  /* ------------------------------------------------------------ the console's MP4 */

  // The console's status; a request that hangs (the lid closed, the Wi-Fi gone) is given up after 6 s
  async function recStatus() {
    const ctl = new AbortController();
    const timer = setTimeout(() => ctl.abort(), 6000);
    try {
      const r = await fetchBusy(keyed('/api/rec'), { cache: 'no-store', signal: ctl.signal });
      if (r.status === 403) { const e = new Error('403'); e.notFound = true; throw e; }
      const st = await r.json();
      if (!st.clip && st.name === name && $('raw')) $('raw').hidden = false; // the clip's .r3d is made (also on the console's MP4 path)
      return st;
    } finally { clearTimeout(timer); }
  }

  let job = 0;           // a newer flow ("another version" picked) stops the console's
  let consoleDl = null;  // the console's MP4 being downloaded

  async function consoleVideo() {
    const my = ++job;
    $('s1').querySelector('b').textContent = t('c1');
    $('s2').querySelector('b').textContent = t('c2');
    $('error').hidden = true;
    let st = info, fails = 0, seen = null, left = 0, lostAt = 0;
    const since = performance.now();
    step(2, '', 0, t('waiting'), '');
    while (st.prep !== 'ready') {
      if (my !== job) return;
      if (st.prep === 'failed' || (st.prep === 'none' && performance.now() - since > 20000)) {
        $('s1').querySelector('b').textContent = t('s1');
        $('s2').querySelector('b').textContent = t('s2');
        report(`console MP4 ${st.prep}: the browser makes the video`);
        $('versions').hidden = true; // (a version picked now would be a second conversion beside this one)
        browserVideo(); // the console could not make it: the browser does
        return;
      }
      const pct = (st.prepPct || 0) / 10, now = performance.now();
      if (!seen && pct > 0) seen = { pct, at: now };
      else if (seen && pct > seen.pct + 1) left = ((100 - pct) * (now - seen.at)) / (pct - seen.pct) / 1000;
      step(1, 'on', pct, Math.floor(pct) + '%', fails >= 2 ? t('reconnect') :
        (st.prep === 'working' ? t('c1x') : t('c1q')) + (left ? ' · ' + t('left', duration(left)) : ''));
      await sleep(1000);
      if (my !== job) return;
      // the console may not answer for a while (its lid closed, the Download screen left and
      // opened again): asked again and again, the page goes on where it was when it answers
      try {
        const next = await recStatus();
        if (next.name !== name) { fail(t('notFound')); return; }
        if (fails >= 2) report(`console back after ${Math.round((performance.now() - lostAt) / 1000)} s without an answer`);
        st = next;
        fails = 0;
      } catch (e) {
        if (e.notFound) { fail(t('notFound')); return; }
        if (++fails === 2) { lostAt = performance.now(); report('console not answering: ' + why(e)); }
        if (fails >= 2 && performance.now() - lostAt > 15 * 60 * 1000) { fail(t('lost'), consoleVideo); return; }
      }
    }
    if (my !== job) return;
    step(1, 'done', 100, t('ready'), '');
    report(`console MP4 ready: ${st.mp4} B after ${Math.round((performance.now() - since) / 1000)} s on the page`);
    $('size').textContent = mb(st.mp4);
    $('eta').textContent = duration(st.mp4 / (WIFI_KBS * 1024));
    const stem = name.replace(/\.r3d$/, '');
    const m = /^(\d{4})(\d{2})(\d{2})_(\d{2})(\d{2})(\d{2})/.exec(name) || [];
    const direct = $('direct');
    direct.href = keyed('/rec/' + encodeURIComponent(stem + '.mp4'));
    direct.download = `3DS ${m[1]}-${m[2]}-${m[3]} ${m[4]}-${m[5]}-${m[6]}.mp4`;
    if (st.mp4 > BIG_MP4) { // too big to hold in a phone's memory: the browser's own download
      direct.textContent = t('direct') + ' · ' + mb(st.mp4);
      direct.hidden = false;
      show('long', t('big', mb(st.mp4)));
      step(2, 'on', 0, '', '');
      direct.addEventListener('click', () => { report('big MP4: direct download tapped'); step(2, 'done', 100, t('ready')); });
      report('big MP4: direct link offered');
      return;
    }
    const parts = [];
    const dl = consoleDl = new Download(keyed('/rec/' + encodeURIComponent(stem + '.mp4')), st.mp4, async (piece) => { parts.push(piece); },
      (g, size, rate) => {
        const rest = rate ? (size - g) / rate : 0;
        step(2, g >= size ? 'done' : 'on', (g / size) * 100, Math.floor((g / size) * 100) + '%',
          `${mb(g)} / ${mb(size)} · ${(rate / 1048576).toFixed(2)} ${t('mbs')}` + (g < size ? ' · ' + t('left', duration(rest)) : ''));
      });
    try {
      await dl.run();
    } catch (e) {
      if (my !== job) return; // another version was picked meanwhile
      report('MP4 download failed: ' + why(e));
      fail(e.notFound ? t('notFound') : t('lost'), e.notFound ? null : consoleVideo);
      return;
    }
    consoleDl = null;
    if (my !== job) return;
    const secs = (performance.now() - dl.t0) / 1000;
    report(`MP4 downloaded: ${dl.got} B in ${secs.toFixed(1)} s (${Math.round(dl.got / 1024 / secs)} KB/s)`);
    step(2, 'done', 100, t('ready'));
    offer(new Blob(parts, { type: 'video/mp4' }));
    direct.addEventListener('click', () => report('direct link tapped after the page download'));
    direct.className = 'btn link'; // if saving from the page does not work on some phone
    direct.textContent = t('directLink');
    direct.hidden = false;
  }

  /* ------------------------------------------------------------ the browser makes it */

  async function browserVideo() {
    if (!LOCAL) {
      $('size').textContent = mb(info.size);
      const etaSec = info.size / (WIFI_KBS * 1024);
      $('eta').textContent = duration(etaSec);
      if (etaSec > 10 * 60) show('long', t('long', duration(etaSec)));
    }
    step(1, 'on', 0, t('waiting'));
    step(2, '', 0, t('waiting'));

    const height = info.both ? 480 : 240;
    const canDraw = typeof OffscreenCanvas !== 'undefined'; // upscales and layouts are drawn on one
    let scale = custom && canDraw ? opts.scale : 1;
    const layout = custom && canDraw ? opts.layout : 'auto';
    let quality = custom ? opts.quality : 'normal';
    // the buttons: the page's choice (a computer, a version asked for); else the console's Buttons In Video
    const inputs = custom ? opts.inputs : info.keys === true; // the console's Buttons In Video, for a recording that kept them
    const view = viewFor({ both: info.both, bottomOnly: info.bottomOnly, height }, layout);
    const fps = info.fps || 30;
    const seconds = trim ? trim.to - trim.from : info.ms / 1000;
    // Discord: under ~3 Mbit/s a bigger picture does not fit (the encoder stays over its rate): 1x then
    if (quality === 'discord' && seconds && discordRate(seconds) < 3000000) scale = 1;
    if (quality === 'discord' && seconds && discordRate(seconds) < DISCORD_MIN) show('long', t('discordLong'));
    // Smooth 60 asked: the encoder is checked at 60 frames a second (the level it needs is higher)
    const wantSmooth = custom && opts.smooth && typeof R3DSmooth !== 'undefined' && fps < 60; // (60 fps: nothing between the frames)
    if (custom && opts.smooth && fps >= 60) report('smooth 60: the recording is 60 fps already, not used');
    const encFps = wantSmooth ? 60 : fps;
    let codec = await fastSupport(view.w * scale, view.h * scale, encFps, info.audio, bitrateFor(view, scale, quality, seconds));
    if (!codec && quality !== 'normal' && quality !== 'discord') { quality = 'normal'; codec = await fastSupport(view.w * scale, view.h * scale, encFps, info.audio, bitrateFor(view, scale, quality)); }
    if (!codec && scale > 1) { scale = 1; codec = await fastSupport(view.w, view.h, encFps, info.audio, bitrateFor(view, 1, quality, seconds)); } // too big for this encoder
    let smooth = null;
    if (codec && wantSmooth) {
      step(2, 'on', 0, t('waiting'), t('optSmooth'));
      try {
        smooth = await R3DSmooth.create(SMOOTH_BASE, report);
        const ms = await smooth.speed();
        const extra = Math.round(seconds * Math.max(0, 60 - fps)); // the frames made (a 30 fps recording to 59.83: ~30 a second)
        const est = (extra * ms) / 1000;
        report(`smooth 60: ${smooth.ep}, ${ms.toFixed(1)} ms a frame, ~${extra} frames, ~${Math.round(est)} s`);
        if (est > 60 || isIOS || isAndroid) show('long', t('smoothSlow', duration(est), extra));
      } catch (e) {
        report('smooth 60 failed: ' + why(e));
        show('long', t('smoothFail', why(e)));
        smooth = null;
      }
    }
    if (codec) {
      const bitrate = bitrateFor(view, scale, quality, seconds);
      report(`browser video: fast, ${JSON.stringify(codec).slice(0, 120)}, ${Math.round(bitrate / 1000)} kbit/s` +
        (inputs ? ', buttons' : '') + (trim ? `, part ${trim.from.toFixed(1)}-${trim.to.toFixed(1)} s` : ''));
      const size = view.w * scale !== 400 || view.h * scale !== height ? ` · ${view.w * scale}×${view.h * scale}` : '';
      const purpose = { high: 'qHigh', edit: 'qEdit', discord: 'qDiscord' }[quality];
      const fit = quality === 'discord' ? { bytes: DISCORD_BYTES, bitrate, again: false } : null;
      run({ fast: true, inputs, trim, fit, smooth,
        label: t(LOCAL ? 'fastPc' : 'fast') + size + (purpose ? ' · ' + t(purpose) : '') + (smooth ? ' · ' + t('smoothLabel') : '') +
          (trim ? ' · ' + t('trimLabel', clock(trim.from), clock(trim.to)) : ''),
        make: (hdr, onTime, conv) => fastConvert(hdr, codec, scale, layout, quality, { conv, inputs, bitrate: fit ? fit.bitrate : bitrate, fps: smooth ? 60 : 0 }) });
      return;
    }
    const mime = liveType();
    report('browser video: ' + (mime ? 'live, ' + mime : 'none possible'));
    if (!mime) {
      step(2, '', 0, '', t('none'));
      return; // the original .r3d link stays
    }
    show('keep', t('keep'));
    const b = $('start');
    b.textContent = t('start');
    b.hidden = false;
    $('s2x').textContent = t('startHint');
    b.onclick = () => {
      b.hidden = true;
      // created and woken inside the tap: browsers let audio start only from a user gesture
      const ctx = new (window.AudioContext || window.webkitAudioContext)();
      ctx.resume();
      run({ label: t('live'), inputs, make: (hdr, onTime, conv) => liveConvert(hdr, mime, onTime, ctx, conv, inputs) });
    };
  }

  main();
})();
