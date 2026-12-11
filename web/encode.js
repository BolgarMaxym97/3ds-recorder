// The recording into a video in the browser (web/app.js): fast (WebCodecs + mp4-muxer) or live
// (MediaRecorder on a canvas, in real time); the size, screens and bitrate of the video.
(function (root) {
  'use strict';

  const AAC_RATE = 48000;
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

  // Local mode: which screens go into the video and where (the composite picture is 400 wide: the top
  // screen above, the bottom one centred under it). blits: [sx, sy, sw, sh, dx, dy] from it; null: as it is.
  // A screen the recording does not have: as recorded. (From r3d2video's layouts, noctis1008-wq.)
  function viewFor(hdr, layout) {
    const hasTop = !hdr.bottomOnly, hasBottom = hdr.both || hdr.bottomOnly, by = hdr.both ? 240 : 0;
    if (layout === 'top' && hasTop && hasBottom) return { w: 400, h: 240, blits: [[0, 0, 400, 240, 0, 0]] };
    if (layout === 'bottom' && hasBottom) return { w: 320, h: 240, blits: [[40, by, 320, 240, 0, 0]] };
    if (layout === 'side' && hdr.both) return { w: 720, h: 240, blits: [[0, 0, 400, 240, 0, 0], [40, 240, 320, 240, 400, 0]] };
    return { w: 400, h: hdr.height, blits: null };
  }
  // the bitrate for a size and purpose: the upscaled pixels are flat blocks, they need far less than
  // scale^2 times the bits; YouTube re-encodes what it gets (more in, better out); editing: all keyframes
  const QUALITY = { normal: 1, high: 1.75, edit: 4, discord: 1 };
  // Discord: the whole file under 10 MB (its limit without Nitro), the sound at 96 kbit/s, a margin for
  // the encoder's swings; at least 250 kbit/s (a long video gets blurry: the page says so)
  const DISCORD_BYTES = 10 * 1000 * 1000, DISCORD_AUDIO = 96000, DISCORD_MIN = 250000;
  const discordRate = (seconds) => Math.floor((DISCORD_BYTES * 8 * 0.85) / Math.max(1, seconds) - DISCORD_AUDIO);
  function bitrateFor(view, scale, quality, seconds = 0) {
    const base = [0, 3500000, 8000000, 12000000][scale] * (view.w * view.h) / (400 * 480);
    const rate = Math.round(Math.max(1500000, base) * (QUALITY[quality] || 1));
    if (quality === 'discord') return Math.max(DISCORD_MIN, Math.min(rate, discordRate(seconds)));
    return rate;
  }

  /* ------------------------------------------------------------ fast: WebCodecs */

  // Safari (iOS 18) gives the AAC decoderConfig.description as a whole ES_Descriptor (tag 0x03)
  // instead of the 2-byte AudioSpecificConfig; the muxer then writes a broken esds (no sound).
  // Take the DecoderSpecificInfo (tag 0x05) out of it (tests/webcodecs, iPhone 2026-11-03).
  function asc(desc) {
    const b = desc instanceof ArrayBuffer ? new Uint8Array(desc) : new Uint8Array(desc.buffer, desc.byteOffset, desc.byteLength);
    if (b[0] !== 0x03) return b;
    const len = (i) => { let n = 0, k = 0; do { n = (n << 7) | (b[i + k] & 0x7f); } while (b[i + k++] & 0x80 && k < 4); return [n, k]; };
    const find = (i, end, tag) => {
      while (i < end) {
        const tg = b[i], [n, k] = len(i + 1), body = i + 1 + k;
        if (tg === tag) return b.slice(body, body + n);
        if (tg === 0x03) {
          const flags = b[body + 2]; let j = body + 3;
          if (flags & 0x80) j += 2; if (flags & 0x40) j += 1 + b[j]; if (flags & 0x20) j += 2;
          const r = find(j, body + n, tag); if (r) return r;
        }
        if (tg === 0x04) { const r = find(body + 13, body + n, tag); if (r) return r; }
        i = body + n;
      }
      return null;
    };
    return find(0, b.length, 0x05) || b;
  }

  async function fastSupport(width, height, fps, audio, bitrate = 2500000) {
    if (typeof VideoEncoder === 'undefined' || typeof VideoFrame === 'undefined') return null;
    if (audio && (typeof AudioEncoder === 'undefined' || typeof AudioData === 'undefined')) return null;
    if (width > 400 && typeof OffscreenCanvas === 'undefined') return null; // the upscale draws on one
    // AAC where the browser has an encoder for it (Safari, Chrome and Edge on Windows and macOS); else
    // Opus, which every browser with WebCodecs encodes (Firefox, Chrome on Linux): still an MP4, made
    // as fast, where it used to be a real-time WebM (issue #17)
    const want = new URLSearchParams(location.search).get('audio'); // tests: ?audio=opus
    let sound = null;
    if (typeof AudioEncoder !== 'undefined') {
      for (const a of want === 'opus' ? ['opus'] : ['mp4a.40.2', 'opus']) {
        try {
          const r = await AudioEncoder.isConfigSupported({ codec: a, sampleRate: AAC_RATE, numberOfChannels: 2, bitrate: a === 'opus' ? 128000 : 160000 });
          if (r.supported) { sound = a; break; }
        } catch (e) { /* next */ }
      }
    }
    if (audio && !sound) return null;
    // H.264 Main may come with B-frames, whose pictures leave the encoder out of order, and the muxer
    // stops at the first time going back ("Timestamps must be monotonically increasing", Firefox on
    // Windows, issue #28). Constrained Baseline has none: first where there is no AAC (Firefox); the
    // AAC browsers keep Main, as tested
    // level 3.1 up to 1280x720 and 108000 macroblocks a second, 4.0 above (245760 a second); 5.1 for the
    // bitrates of the YouTube / editing purposes (4.0 stops at 20 Mbit/s) and for more macroblocks a second
    // (Smooth 60: 2x or 3x at 60 frames a second)
    const mbs = Math.ceil(width / 16) * Math.ceil(height / 16), mbps = mbs * fps;
    const lv = bitrate > 20000000 || mbps > 245760 ? '33' : mbs > 3600 || mbps > 108000 ? '28' : '1f';
    const order = sound === 'mp4a.40.2' ? ['avc1.4d40' + lv, 'avc1.42e0' + lv, 'avc1.640028'] : ['avc1.42e0' + lv];
    for (const c of order) {
      try {
        const r = await VideoEncoder.isConfigSupported({ codec: c, width, height, bitrate, framerate: fps });
        if (r.supported) return { video: c, audio: audio ? sound : null };
      } catch (e) { /* next */ }
    }
    return null;
  }

  function opusHead(desc) {
    const b = desc instanceof ArrayBuffer ? new Uint8Array(desc) : new Uint8Array(desc.buffer, desc.byteOffset, desc.byteLength);
    return b.length >= 19 && String.fromCharCode(...b.subarray(0, 8)) === 'OpusHead';
  }

  // Streaming resampler, stereo s16 at `from` Hz -> stereo s16 at `to` Hz (Catmull-Rom).
  class Resampler {
    constructor(from, to) { this.step = from / to; this.pos = 0; this.hist = new Float32Array(8); this.have = 0; }
    run(inp) { // Int16Array stereo -> Int16Array stereo
      const n = inp.length / 2;
      const src = new Float32Array((n + 4) * 2); // 3 frames of history, then the new ones
      src.set(this.hist.subarray(0, 6));
      for (let i = 0; i < inp.length; i++) src[6 + i] = inp[i];
      const total = n + 3;
      const out = [];
      let p = this.pos;
      while (p + 2 < total) {
        const i = Math.floor(p), f = p - i;
        for (let ch = 0; ch < 2; ch++) {
          const y0 = src[2 * i + ch], y1 = src[2 * (i + 1) + ch], y2 = src[2 * (i + 2) + ch], y3 = src[2 * (i + 3) + ch];
          const v = y1 + 0.5 * f * (y2 - y0 + f * (2 * y0 - 5 * y1 + 4 * y2 - y3 + f * (3 * (y1 - y2) + y3 - y0)));
          out.push(v > 32767 ? 32767 : v < -32768 ? -32768 : Math.round(v));
        }
        p += this.step;
      }
      this.hist.set(src.subarray(2 * n, 2 * n + 6));
      this.pos = p - n;
      return Int16Array.from(out);
    }
  }

  // more: { conv (R3D.Converter: its button presses), inputs (draw them), bitrate }
  function fastConvert(hdr, codecs, scale, layout = 'auto', quality = 'normal', more = {}) {
    const view = viewFor(hdr, layout);
    const I = typeof R3DInputs !== 'undefined' ? R3DInputs : null;
    const inputsOn = !!(more.inputs && I && more.conv && more.conv.inputs);
    const inLayout = inputsOn ? I.layout(I.screensFor(hdr, layout)) : null;
    let inState = null, inPatches = [];
    const W = view.w * scale, H = view.h * scale;
    const codec = codecs.video, opus = codecs.audio === 'opus';
    const withAudio = !!(hdr.audio && codecs.audio); // the codec was chosen from the file's details: they agree, but in case
    // the MP4 in 16 MB pieces, not one ArrayBuffer: Firefox makes no Blob of a buffer over 2 GB (issue #35:
    // 3x for editing). With fastStart 'in-memory' the muxer writes them in order, the same bytes as before
    const parts = [];
    let partsEnd = 0, partsOk = true;
    const target = new Mp4Muxer.StreamTarget({ chunked: true, onData: (data, pos) => {
      if (pos !== partsEnd) partsOk = false;
      parts.push(data);
      partsEnd = pos + data.byteLength;
    } });
    const muxer = new Mp4Muxer.Muxer({
      target,
      // no frameRate: with it the track's clock ticks at the fps (30 a second) and every frame's time is
      // rounded to 1/30 s, so frames captured on the console's refresh grid (59.83 Hz, every second
      // refresh: 29.92 a second) got durations of 0 and 2 ticks here and there. The muxer's own clock
      // (57600 a second) keeps their times; it is a multiple of every fps a recording has.
      video: { codec: 'avc', width: W, height: H },
      audio: withAudio ? { codec: opus ? 'opus' : 'aac', numberOfChannels: 2, sampleRate: AAC_RATE } : undefined,
      fastStart: 'in-memory',
      firstTimestampBehavior: 'offset',
    });
    let error = null, errorFrom = '', nIn = 0;
    // a muxer error inside the callback (a timestamp going back) is kept, not lost: the file would be broken
    const venc = new VideoEncoder({ output: (c, m) => { try { muxer.addVideoChunk(c, m); } catch (e) { error = error || e; errorFrom = errorFrom || 'muxer'; } }, error: (e) => { error = e; errorFrom = 'video encoder'; } });
    // Discord: a size to keep, a constant bit rate (Chrome went 34% over a variable one there, 2026-11-22)
    venc.configure({ codec, width: W, height: H, bitrate: more.bitrate || bitrateFor(view, scale, quality), framerate: more.fps || hdr.fps, latencyMode: 'quality',
      ...(quality === 'discord' ? { bitrateMode: 'constant' } : {}), avc: { format: 'avc' } });
    // 2x / 3x, another layout or the buttons: each picture drawn (bigger) with no smoothing (nearest neighbour), on the GPU
    const drawn = scale > 1 || view.blits || inputsOn;
    const small = drawn ? new OffscreenCanvas(400, hdr.height) : null;
    const big = drawn ? new OffscreenCanvas(W, H) : null;
    const blits = view.blits || [[0, 0, 400, hdr.height, 0, 0]];
    const allKeys = quality === 'edit';
    const bigCtx = big && big.getContext('2d');
    if (bigCtx) bigCtx.imageSmoothingEnabled = false;
    let aenc = null, rs = null, aOut = 0, pend = [], pendN = 0;
    if (withAudio) {
      aenc = new AudioEncoder({
        output: (c, m) => {
          if (!opus && m && m.decoderConfig && m.decoderConfig.description)
            m = { ...m, decoderConfig: { ...m.decoderConfig, description: asc(m.decoderConfig.description) } };
          // Opus: the muxer copies an OpusHead from it (and throws on a short one); without it, it writes its own
          if (opus && m && m.decoderConfig && m.decoderConfig.description && !opusHead(m.decoderConfig.description))
            m = { ...m, decoderConfig: { ...m.decoderConfig, description: undefined } };
          try { muxer.addAudioChunk(c, m); } catch (e) { error = error || e; }
        },
        error: (e) => { error = e; errorFrom = 'audio encoder'; },
      });
      const aRate = quality === 'discord' ? DISCORD_AUDIO : opus ? 128000 : 160000;
      aenc.configure(opus ? { codec: 'opus', sampleRate: AAC_RATE, numberOfChannels: 2, bitrate: aRate }
        : { codec: 'mp4a.40.2', sampleRate: AAC_RATE, numberOfChannels: 2, bitrate: aRate });
      rs = new Resampler(hdr.audioRate / 1000, AAC_RATE);
    }
    let picture = -1, base = null;
    const usPerFrame = hdr.perNum / hdr.perDen; // the converter's grid (a whole number of console refreshes)
    const audioBlock = (s) => { // f32-planar: the format checked on the iPhone (tests/webcodecs)
      const frames = s.length / 2;
      const data = new Float32Array(frames * 2);
      for (let i = 0; i < frames; i++) { data[i] = s[2 * i] / 32768; data[frames + i] = s[2 * i + 1] / 32768; }
      const ad = new AudioData({ format: 'f32-planar', sampleRate: AAC_RATE, numberOfFrames: frames, numberOfChannels: 2, timestamp: Math.round(aOut * 1e6 / AAC_RATE), data });
      aOut += frames;
      aenc.encode(ad);
      ad.close();
    };
    return {
      // atUs: the recording's time of this frame (the buttons then); timeUs: its time in the video
      frame(rgba, index, pic, timeUs, atUs) {
        if (error) throw error;
        nIn++;
        let inNew = false;
        if (inputsOn) {
          const st = more.conv.inputs.at(atUs === undefined ? index * usPerFrame : atUs);
          if (!I.same(st, inState)) {
            inState = { ...st };
            inNew = true;
            inPatches = I.patches(inLayout, inState, view.w, view.h, scale).map((p) => {
              const c = new OffscreenCanvas(p.w, p.h);
              c.getContext('2d').putImageData(new ImageData(p.data, p.w, p.h), 0, 0);
              return { c, x: p.x, y: p.y };
            });
          }
        }
        if (pic !== picture || !base || inNew) { // a new picture; repeats share its memory
          if (base) base.close();
          if (big) {
            small.getContext('2d').putImageData(new ImageData(rgba, 400, hdr.height), 0, 0);
            for (const [sx, sy, sw, sh, dx, dy] of blits) bigCtx.drawImage(small, sx, sy, sw, sh, dx * scale, dy * scale, sw * scale, sh * scale);
            for (const p of inPatches) bigCtx.drawImage(p.c, p.x, p.y);
            base = new VideoFrame(big, { timestamp: 0 });
          } else {
            base = new VideoFrame(rgba, { format: 'RGBA', codedWidth: 400, codedHeight: hdr.height, timestamp: 0 });
          }
          picture = pic;
        }
        // timeUs: the picture's capture time (R3D.Converter vfr); without it the frame sits on the fps grid
        const f = timeUs === undefined
          ? new VideoFrame(base, { timestamp: Math.round(index * usPerFrame), duration: Math.round(usPerFrame) })
          : new VideoFrame(base, { timestamp: index === 0 ? 0 : Math.round(timeUs), duration: Math.round(usPerFrame) });
        venc.encode(f, { keyFrame: allKeys || index % ((more.fps || hdr.fps) * 2) === 0 });
        f.close();
      },
      audio(s) {
        if (!rs) return; // no audio track
        const r = rs.run(s);
        pend.push(r); pendN += r.length;
        if (pendN >= 2048 * 2) {
          const all = new Int16Array(pendN); let o = 0;
          for (const p of pend) { all.set(p, o); o += p.length; }
          pend = []; pendN = 0;
          audioBlock(all);
        }
      },
      // for the report when it fails ("EncodingError: Encoding task did not complete", Old 2DS .r3d of 363 MB, 2026-12-10)
      info() {
        return `${errorFrom || 'no encoder error'}, ${nIn} frames in, ${codec} ${W}x${H} ${more.bitrate || bitrateFor(view, scale, quality)} b/s, ` +
          `video ${venc.state} queue ${venc.encodeQueueSize}, audio ${aenc ? aenc.state : 'none'}, ${partsEnd} B out`;
      },
      async wait() { // keeps the encoders' queues short
        while (!error && (venc.encodeQueueSize > 24 || (aenc && aenc.encodeQueueSize > 24))) await sleep(4);
        if (error) throw error;
      },
      async finish() {
        if (aenc && pendN) {
          const all = new Int16Array(pendN); let o = 0;
          for (const p of pend) { all.set(p, o); o += p.length; }
          audioBlock(all);
        }
        if (base) base.close();
        await venc.flush();
        if (aenc) await aenc.flush();
        if (error) throw error;
        muxer.finalize();
        if (!partsOk) throw new Error('MP4 written out of order');
        return new Blob(parts, { type: 'video/mp4' });
      },
    };
  }

  /* ------------------------------------------------------------ live: MediaRecorder */

  function liveType() {
    if (typeof MediaRecorder === 'undefined' || !HTMLCanvasElement.prototype.captureStream) return null;
    const types = ['video/mp4;codecs=avc1.42E01E,mp4a.40.2', 'video/mp4;codecs=avc1,mp4a.40.2', 'video/mp4;codecs=avc1,opus',
      'video/mp4', 'video/webm;codecs=vp9,opus', 'video/webm;codecs=vp8,opus', 'video/webm'];
    const want = new URLSearchParams(location.search).get('type'); // tests: ?type=webm
    return types.filter((m) => !want || m.indexOf(want) >= 0)
      .find((m) => { try { return MediaRecorder.isTypeSupported(m); } catch (e) { return false; } }) || null;
  }

  // Plays the recording onto a canvas in real time and records the canvas and the sound. While the
  // download is behind (or the page is hidden) the recording pauses and so does the media clock.
  // The AudioContext itself keeps running (no suspend()), sound goes out in short pieces a little
  // ahead; a pause stops them and the rest is played again after it.
  function liveConvert(hdr, mime, onTime, ctx, conv, inputs) {
    const I = typeof R3DInputs !== 'undefined' ? R3DInputs : null;
    const inputsOn = !!(inputs && I && conv && conv.inputs);
    const inLayout = inputsOn ? I.layout(I.screensFor(hdr, 'auto')) : null;
    let inState = null;
    const canvas = document.getElementById('canvas');
    canvas.height = hdr.height;
    const g = canvas.getContext('2d');
    const dest = ctx.createMediaStreamDestination();
    // A constant silent source: with nothing playing (silence is not stored, and nothing plays
    // while paused) Chrome's MP4 recorder stops taking sound for good (headless Chrome
    // 2026-11-05: 2-26 s of sound in a 36 s video). With it, pauses are fine (12 in a row).
    const keep = ctx.createConstantSource ? ctx.createConstantSource() : ctx.createOscillator();
    if (keep.offset) keep.offset.value = 0;
    const mute = ctx.createGain();
    mute.gain.value = keep.offset ? 1 : 0;
    keep.connect(mute);
    mute.connect(dest);
    keep.start();
    const stream = new MediaStream([...canvas.captureStream(hdr.fps).getVideoTracks(), ...dest.stream.getAudioTracks()]);
    const rec = new MediaRecorder(stream, { mimeType: mime, videoBitsPerSecond: 1500000, audioBitsPerSecond: 128000 });
    const parts = [];
    rec.ondataavailable = (e) => { if (e.data && e.data.size) parts.push(e.data); };
    const rate = hdr.audioRate / 1000;
    const PIECE = 4096;       // samples per scheduled piece (~0.125 s)
    const LOOKAHEAD = 0.4;    // seconds of sound scheduled ahead
    const pics = [];          // { index, img } distinct pictures, in order
    let lastIndex = -1, picture = -1;
    let audioIn = 0;          // samples received
    const queue = [];         // { pos, data } not scheduled yet, in order
    let playing = [];         // { src, at, pos, data } scheduled
    let t0 = 0, pausedTotal = 0, pausedAt = 0, started = false, paused = true, ended = false, done = false;
    const media = () => (!started ? 0 : (paused ? pausedAt : ctx.currentTime) - t0 - pausedTotal);
    const ctxTime = (m) => t0 + pausedTotal + m;
    const aheadVideo = () => (lastIndex + 1) / hdr.rate - media();
    // sound is known up to what arrived, and up to ~0.5 s before the last picture: in the file it
    // lags its video by < 0.3 s, and where nothing arrived the recording was silent (not stored)
    const aheadAudio = () => (hdr.audio ? Math.max(audioIn / rate, (lastIndex + 1) / hdr.rate - 0.5) - media() : 99);
    const scheduleAhead = () => {
      const until = media() + LOOKAHEAD;
      while (queue.length && queue[0].pos / rate < until) {
        const q = queue.shift();
        const n = q.data.length / 2;
        const buf = ctx.createBuffer(2, n, rate);
        const l = buf.getChannelData(0), r = buf.getChannelData(1);
        for (let i = 0; i < n; i++) { l[i] = q.data[2 * i] / 32768; r[i] = q.data[2 * i + 1] / 32768; }
        const src = ctx.createBufferSource();
        src.buffer = buf;
        src.connect(dest);
        const at = ctxTime(q.pos / rate), now = ctx.currentTime;
        if (at >= now) src.start(at);
        else src.start(now, Math.min(now - at, buf.duration)); // late: keep it in step with the picture
        playing.push({ src, at, pos: q.pos, data: q.data });
      }
      playing = playing.filter((p) => p.at + p.data.length / 2 / rate > ctx.currentTime - 1);
    };
    const pause = () => {
      if (paused || !started) return; // before the start nothing runs yet
      paused = true;
      pausedAt = ctx.currentTime;
      if (rec.state === 'recording') rec.pause(); // stopped already (the page hidden after the save): nothing to pause
      const back = [];
      for (const p of playing) { // what is not heard yet goes back to the queue
        const end = p.at + p.data.length / 2 / rate;
        if (end <= pausedAt) continue;
        try { p.src.stop(); } catch (e) { /* already stopped */ }
        const played = p.at < pausedAt ? Math.floor((pausedAt - p.at) * rate) : 0;
        back.push({ pos: p.pos + played, data: p.data.subarray(played * 2) });
      }
      playing = [];
      queue.unshift(...back);
    };
    const resume = () => {
      if (!paused || document.hidden) return;
      if (!started) {
        started = true;
        t0 = ctx.currentTime + 0.15;
        pausedTotal = 0;
        rec.start(1000);
      } else {
        pausedTotal += ctx.currentTime - pausedAt;
        if (rec.state === 'paused') rec.resume();
      }
      paused = false;
      scheduleAhead();
    };
    let finish = null;
    const tick = () => {
      if (done) return;
      const ok = ended || (aheadVideo() > 0.25 && aheadAudio() > 0.25);
      if (!paused && !ok) pause();
      if (paused && !document.hidden && (ended || (aheadVideo() > 0.8 && aheadAudio() > 0.6))) resume();
      if (!paused) {
        scheduleAhead();
        const idx = Math.floor(media() * hdr.rate);
        let k = -1;
        for (let i = 0; i < pics.length && pics[i].index <= idx; i++) k = i;
        if (k >= 0) { g.putImageData(pics[k].img, 0, 0); pics.splice(0, k); } // keep the shown one
        if (ended && idx > lastIndex + 2 && !queue.length) finish();
      }
      onTime(media(), paused);
      requestAnimationFrame(tick);
    };
    document.addEventListener('visibilitychange', () => { if (document.hidden) pause(); });
    const result = new Promise((resolve, reject) => {
      finish = () => {
        if (done) return;
        done = true;
        rec.onstop = () => { ctx.close(); resolve(new Blob(parts, { type: mime.split(';')[0] })); };
        rec.onerror = (e) => reject(e.error || new Error('MediaRecorder'));
        setTimeout(() => rec.stop(), 200); // the last sound piece reaches the recorder
      };
    });
    requestAnimationFrame(tick);
    let pend = [], pendN = 0;
    const pushAudio = (force) => {
      while (pendN >= PIECE * 2 || (force && pendN)) {
        const n = Math.min(pendN, PIECE * 2);
        const piece = new Int16Array(n);
        let o = 0;
        while (o < n) {
          const h = pend[0], k = Math.min(h.length, n - o);
          piece.set(h.subarray(0, k), o);
          o += k;
          if (k === h.length) pend.shift(); else pend[0] = h.subarray(k);
        }
        pendN -= n;
        queue.push({ pos: audioIn - (pendN + n) / 2, data: piece });
      }
    };
    return {
      frame(rgba, index, pic) {
        let inNew = false;
        if (inputsOn) {
          const st = conv.inputs.at((index * 1e6) / hdr.rate);
          if (!I.same(st, inState)) { inState = { ...st }; inNew = true; }
        }
        if (pic !== picture || inNew) {
          const copy = new Uint8ClampedArray(rgba);
          if (inputsOn) I.drawRgba(copy, 400, hdr.height, inLayout, inState);
          pics.push({ index, img: new ImageData(copy, 400, hdr.height) });
          picture = pic;
        }
        lastIndex = index;
      },
      audio(s) {
        pend.push(s);
        pendN += s.length;
        audioIn += s.length / 2;
        pushAudio(false);
      },
      hungry() { // decoded pictures are large: keep about a second ahead of what is shown
        return !done && (aheadVideo() < 1.2 || (aheadAudio() < 1.2 && aheadVideo() < 8));
      },
      async finish() {
        pushAudio(true);
        ended = true;
        return result;
      },
    };
  }

  root.R3DEncode = { viewFor, bitrateFor, discordRate, QUALITY, DISCORD_BYTES, DISCORD_MIN, fastSupport, fastConvert, liveType, liveConvert };
  if (typeof module !== 'undefined') module.exports = root.R3DEncode;
})(typeof globalThis !== 'undefined' ? globalThis : this);
