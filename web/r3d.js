/*
 * .r3d decoding for the phone page: a JS port of tools/r3dconv (codec/include/r3d_format.h,
 * codec/source/codec.c XR32 and Q565, codec/source/huff.c, tools/r3dconv/audio_place.h + audio_eq.h). It must give the same
 * pictures and the same samples as r3dconv (tests/web/compare.mjs checks it byte for byte).
 *
 *   const conv = new R3D.Converter({ onHeader, onFrame, onAudio, onEnd });
 *   conv.push(uint8Array) ... (the file's bytes in order, any piece sizes)
 *   conv.finish()
 *
 * onHeader(h)           { fps, both, audio, audioRate (mHz), width 400, height 480 / 240 }
 * new R3D.Converter(cb, { vfr: true }): a frame only when the picture changed, at the time the
 * recorder captured it: onFrame(rgba, n, picture, timeUs). The console captures 29.92 pictures a
 * second and its two screens at different moments, so on a 30 a second grid each screen repeats a
 * frame every few seconds (prep/source/prep.c GRID_HZ: the same rule).
 * onFrame(rgba, index, picture)  one output frame at h.fps (constant rate, as r3dconv emits
 *                       them): RGBA, width x height, top screen above, bottom centred under it
 *                       (a bottom-screen-only recording: 400 x 240, the bottom screen centred).
 *                       The buffer is reused: copy or encode it before returning. `picture`
 *                       changes only when the image does (static scenes repeat one picture).
 * onAudio(int16)        stereo samples (L R L R ...) at audioRate / 1000 Hz, in order, gaps as
 *                       silence, lost frames filled in, through the treble cut.
 * onEnd(info)           { frames, seconds, audioSamples }
 * new R3D.Converter(cb, { eq: false }): the sound as the DSP mixed it, without the treble cut
 * (r3dconv --no-eq).
 */
(function (root) {
  'use strict';

  const M = {
    FILE: 0x42443352, FRAME: 0x46443352, XFRAME: 0x58443352, YFRAME: 0x59443352, HFRAME: 0x48443352, QFRAME: 0x51443352, CFRAME: 0x43443352, DFRAME: 0x44443352,
    PAD: 0x50443352, AUDIO: 0x41443352, DSPMEM: 0x4d443352, END: 0x45443352, INPUT: 0x49443352, VOICE: 0x56443352,
  };
  const FILE_INPUT = 2, FILE_VOICE = 4, FILE_MAIN_BOTTOM = 8;
  // a record of a type this reader does not know that it may step over (r3d_format.h r3d_skippable)
  const skippable = (magic, len) => (magic & 0xffffff) === 0x443352 && (len & 15) === 0 && len <= (1 << 20);
  const SCREEN_KEY = 0x40;
  const MODE_FULL_TOP = 3, MODE_FULL_BOTTOM = 5;
  const AUDIO_RATE_MHZ = 32728498;
  const REFRESH_US = 16713; // the console's screen refresh, 59.83 Hz (codec/include/r3d_format.h R3D_REFRESH_US)
  const AUDIO_RAW = 2;

  // audio_place.h
  const AUDIO_BREAK_US = 30000;
  const AUDIO_BEHIND_FRAMES = 2;
  const AUDIO_BEHIND_HARSH_PCT = 70;
  const AUDIO_AHEAD_FRAMES = 8;
  const AUDIO_CONCEAL_MAX = 8;
  // audio_eq.h
  const EQ_FREQ_HZ = 4000.0, EQ_GAIN_DB = -8.0, EQ_Q = 0.70710678;

  /* ------------------------------------------------------------ XR32 (codec.c) */

  // Returns false on a damaged frame. `frame` holds the previous picture (delta frames).
  function xr32Decode(inp, frame, key) {
    const n = frame.length;
    const len = inp.length;
    let pos = 0, i = 0;
    while (pos + 2 <= len) {
      const t = inp[pos] | (inp[pos + 1] << 8);
      pos += 2;
      const words = ((t & 0x7fff) + 1) * 2;
      if (i + words > n) return false;
      if (t & 0x8000) {
        if (pos + words * 2 > len) return false;
        if (key) {
          for (let k = 0; k < words; k++, pos += 2) frame[i + k] = inp[pos] | (inp[pos + 1] << 8);
        } else {
          for (let k = 0; k < words; k++, pos += 2) frame[i + k] ^= inp[pos] | (inp[pos + 1] << 8);
        }
      } else if (key) {
        frame.fill(0, i, i + words);
      }
      i += words;
    }
    return pos === len && i === n;
  }

  /* ------------------------------------------------------------ C420 (codec.c) */

  // A frame on its own at half the bytes (codec_c420_decode): one 32-bit word for 2 x 2 pixels.
  // Returns false on a wrong size.
  function c420Decode(inp, frame, cols, patch = false) {
    const rows = 240;
    if (frame.length !== cols * rows) return false;
    if (patch ? cols !== 320 || inp.length < 2400 || inp.length >= 76800 || (inp.length & 15)
              : inp.length !== cols * rows) return false;
    const clamp = (v, max) => (v < 0 ? 0 : v > max ? max : v);
    const pixel = (y, o, co, cg) => {
      const s = 4 * y + 2 - o, t = s - 2 * cg;
      return (clamp((t + 2 * co + 2) >> 2, 31) << 11) | (clamp((s + 2 * cg + 1) >> 1, 63) << 5) |
        clamp((t - 2 * co + 2) >> 2, 31);
    };
    let p = patch ? 2400 : 0, bit = 0;
    for (let c = 0; c < cols; c += 2) {
      const a = c * rows, b = a + rows;
      for (let r = 0; r < rows; r += 2, bit++) {
        if (patch && !(inp[bit >> 3] & (1 << (bit & 7)))) continue;
        if (p + 4 > inp.length) return false;
        const lo = inp[p] | (inp[p + 1] << 8) | (inp[p + 2] << 16), hi = inp[p + 3];
        const co = (((lo >> 20) & 15) | ((hi & 3) << 4)) - 32, cg = (hi >> 2) - 32;
        frame[a + r] = pixel(lo & 31, 0, co, cg);
        frame[a + r + 1] = pixel((lo >> 5) & 31, 2, co, cg);
        frame[b + r] = pixel((lo >> 10) & 31, 2, co, cg);
        frame[b + r + 1] = pixel((lo >> 15) & 31, 1, co, cg);
        p += 4;
      }
    }
    if (inp.length - p >= 16) return false;
    while (p < inp.length) if (inp[p++]) return false;
    return true;
  }

  /* ------------------------------------------------------------ Q565 (codec.c) */

  // A frame on its own (codec_q565_decode). Returns false on a damaged frame.
  function q565Decode(inp, frame) {
    const n = frame.length, size = inp.length, index = new Uint16Array(64);
    let prev = 0, pos = 0, i = 0;
    const hash = (px) => Math.imul(px, 0x9e3779b1) >>> 26;
    while (i < n) {
      if (pos >= size) return false;
      const b = inp[pos++];
      if (b === 0xfe) {
        if (pos + 2 > size) return false;
        prev = inp[pos] | (inp[pos + 1] << 8);
        pos += 2;
        index[hash(prev)] = prev;
      } else if ((b & 0xc0) === 0xc0) {
        const k = (b & 0x3f) + 1;
        if (i + k > n) return false;
        frame.fill(prev, i, i + k);
        i += k;
        continue;
      } else if ((b & 0xc0) === 0) {
        prev = index[b];
      } else {
        let sr, sg, sb;
        if ((b & 0xc0) === 0x40) {
          sr = ((b >> 4) & 3) - 2;
          sg = ((b >> 2) & 3) - 2;
          sb = (b & 3) - 2;
        } else {
          if (pos >= size) return false;
          const b2 = inp[pos++];
          sg = (b & 0x3f) - 32;
          const half = ((sg + 32) >> 1) - 16;
          sr = (b2 >> 4) - 8 + half;
          sb = (b2 & 15) - 8 + half;
        }
        const r = ((prev >> 11) + sr) & 31, g = (((prev >> 5) & 63) + sg) & 63, bl = ((prev & 31) + sb) & 31;
        prev = (r << 11) | (g << 5) | bl;
        index[hash(prev)] = prev;
      }
      frame[i++] = prev;
    }
    return pos === size;
  }

  /* ------------------------------------------------------------ Huffman over XR32 (huff.c) */

  const HUFF_MAX_BITS = 12, HUFF_HEADER = 4 + 256;
  const huffTables = [new Uint16Array(1 << HUFF_MAX_BITS), new Uint16Array(1 << HUFF_MAX_BITS)];

  // Decoding table from 128 packed bytes of code lengths; false if they are not a valid code.
  function huffTable(inp, at, table) {
    const len = new Uint8Array(256);
    let kraft = 0;
    for (let k = 0; k < 128; k++) {
      len[2 * k] = inp[at + k] & 15;
      len[2 * k + 1] = inp[at + k] >> 4;
    }
    for (let sym = 0; sym < 256; sym++) {
      if (len[sym] > HUFF_MAX_BITS) return false;
      if (len[sym]) kraft += 1 << (HUFF_MAX_BITS - len[sym]);
    }
    if (kraft > (1 << HUFF_MAX_BITS)) return false;
    table.fill(0);
    // canonical codes (build_codes), bit-reversed: least significant bit first
    const count = new Uint32Array(HUFF_MAX_BITS + 1), next = new Uint32Array(HUFF_MAX_BITS + 2);
    for (let sym = 0; sym < 256; sym++) count[len[sym]]++;
    count[0] = 0;
    let c = 0;
    for (let b = 1; b <= HUFF_MAX_BITS; b++) {
      c = (c + count[b - 1]) << 1;
      next[b] = c;
    }
    for (let sym = 0; sym < 256; sym++) {
      const l = len[sym];
      if (!l) continue;
      let v = next[l]++, r = 0;
      for (let k = 0; k < l; k++, v >>>= 1) r = (r << 1) | (v & 1);
      const e = (sym << 4) | l;
      for (let x = r; x < (1 << HUFF_MAX_BITS); x += 1 << l) table[x] = e;
    }
    return true;
  }

  // An R3DH frame straight into the picture (huff_xr32_decode). Returns false on a damaged frame.
  function huffXr32Decode(inp, frame, key) {
    const size = inp.length, n = frame.length;
    if (size < HUFF_HEADER) return false;
    const raw = (inp[0] | (inp[1] << 8) | (inp[2] << 16) | (inp[3] << 24)) >>> 0;
    if (raw & 1) return false;
    const t0 = huffTables[0], t1 = huffTables[1];
    if (!huffTable(inp, 4, t0) || !huffTable(inp, 4 + 128, t1)) return false;
    let p = HUFF_HEADER, acc = 0, nb = 0, zf = 0, bad = false;
    const sym = (tab) => {
      if (nb < 16) {
        if (p + 2 <= size) {
          acc = (acc | ((inp[p] | (inp[p + 1] << 8)) << nb)) >>> 0;
          p += 2;
        } else {
          zf += 16;
        }
        nb += 16;
      }
      const e = tab[acc & 0xfff], l = e & 15;
      if (!l) { bad = true; return 0; }
      acc >>>= l;
      nb -= l;
      return e >> 4;
    };
    let left = raw / 2, i = 0;
    while (left) {
      const t = sym(t0) | (sym(t1) << 8);
      if (bad) return false;
      left--;
      const words = ((t & 0x7fff) + 1) * 2;
      if (i + words > n) return false;
      if (t & 0x8000) {
        if (words > left) return false;
        left -= words;
        for (let k = 0; k < words; k++) {
          const v = sym(t0) | (sym(t1) << 8);
          if (key) frame[i + k] = v; else frame[i + k] ^= v;
        }
        if (bad || zf > 32) return false;
      } else if (key) {
        frame.fill(0, i, i + words);
      }
      i += words;
    }
    return i === n && zf <= nb;
  }

  /* ------------------------------------------------------------ audio (audio_place.h, audio_eq.h) */

  // C's lrint (round half to even), for the filter's output
  function rint(y) {
    const r = Math.round(y);
    return (r - y === 0.5 && (r & 1)) ? r - 1 : r;
  }

  class Eq {
    constructor(rateHz) {
      const A = Math.pow(10.0, EQ_GAIN_DB / 40.0), w0 = 2.0 * Math.PI * EQ_FREQ_HZ / rateHz;
      const c = Math.cos(w0), alpha = Math.sin(w0) / (2.0 * EQ_Q), sa = 2.0 * Math.sqrt(A) * alpha;
      const a0 = (A + 1) - (A - 1) * c + sa;
      this.b0 = A * ((A + 1) + (A - 1) * c + sa) / a0;
      this.b1 = -2.0 * A * ((A - 1) + (A + 1) * c) / a0;
      this.b2 = A * ((A + 1) + (A - 1) * c - sa) / a0;
      this.a1 = 2.0 * ((A - 1) - (A + 1) * c) / a0;
      this.a2 = ((A + 1) - (A - 1) * c - sa) / a0;
      this.z1 = [0, 0];
      this.z2 = [0, 0];
    }
    run(s) { // Int16Array stereo, in place
      const { b0, b1, b2, a1, a2, z1, z2 } = this;
      for (let i = 0; i < s.length; i += 2) {
        for (let ch = 0; ch < 2; ch++) {
          const x = s[i + ch];
          let y = b0 * x + z1[ch];
          z1[ch] = b1 * x - a1 * y + z2[ch];
          z2[ch] = b2 * x - a2 * y;
          y = y > 32767.0 ? 32767.0 : y < -32768.0 ? -32768.0 : y;
          s[i + ch] = rint(y);
        }
      }
    }
  }

  // voice_mix.h: the player's voice (R3DV) into the game's sound, the same arithmetic
  const VOICE = { RING: 16384, MAX_IN: 1024, JUMP: 655, STRETCH: 2, LAG_US: 200000, CUT_HZ: 90.0, BASE_Q12: 16345,
    MIC_PCT: 100, GAME_PCT: 20, MIC_MAX: 300, HOP: 256 };

  // voice_clean.h: the steady noise taken out of the voice
  const VC = { FFT: 512, BINS: 257, PARTS: 8, PART_HOPS: 12, MIN: 0.2, OVER: 2.0 };
  class VoiceClean {
    constructor() {
      const F = VC.FFT, arr = (n, v) => new Float64Array(n).fill(v);
      this.win = arr(F, 0).map((_, i) => Math.sin(Math.PI * (i + 0.5) / F));
      this.tc = arr(F / 2, 0).map((_, i) => Math.cos(2.0 * Math.PI * i / F));
      this.ts = arr(F / 2, 0).map((_, i) => -Math.sin(2.0 * Math.PI * i / F));
      this.re = arr(F, 0); this.im = arr(F, 0);
      this.prev = arr(F / 2, 0); this.ola = arr(F / 2, 0);
      this.pow = arr(VC.BINS, 0); this.low = arr(VC.BINS, 1e30); this.gp = arr(VC.BINS, 1);
      this.part = Array.from({ length: VC.PARTS }, () => arr(VC.BINS, 1e30));
      this.hops = this.at = 0;
      this.warm = false;
    }
    fft(dir) {
      const { re, im, tc, ts } = this, F = VC.FFT;
      for (let i = 1, j = 0; i < F; i++) {
        let b = F >> 1;
        for (; j & b; b >>= 1) j ^= b;
        j ^= b;
        if (i < j) {
          const r = re[i], m = im[i];
          re[i] = re[j]; im[i] = im[j];
          re[j] = r; im[j] = m;
        }
      }
      for (let len = 2; len <= F; len <<= 1) {
        const half = len >> 1, step = F / len;
        for (let k = 0; k < half; k++) {
          const wr = tc[k * step], wi = dir * ts[k * step];
          for (let i = k; i < F; i += len) {
            const j = i + half;
            const r = re[j] * wr - im[j] * wi, m = re[j] * wi + im[j] * wr;
            re[j] = re[i] - r; im[j] = im[i] - m;
            re[i] += r; im[i] += m;
          }
        }
      }
    }
    learn() {
      const { re, im, pow, low } = this;
      for (let k = 0; k < VC.BINS; k++) {
        const p = re[k] * re[k] + im[k] * im[k];
        pow[k] = this.warm ? 0.85 * pow[k] + 0.15 * p : p;
        if (pow[k] < low[k]) low[k] = pow[k];
      }
      this.warm = true;
      if (++this.hops < VC.PART_HOPS) return;
      this.hops = 0;
      this.part[this.at].set(low);
      this.at = (this.at + 1) % VC.PARTS;
      low.set(pow);
    }
    gain(k) {
      let floor = this.low[k];
      for (const p of this.part) if (p[k] < floor) floor = p[k];
      const over = (this.re[k] * this.re[k] + this.im[k] * this.im[k]) / (floor * VC.OVER + 1e-3);
      const xi = 0.96 * this.gp[k] + 0.04 * (over > 1.0 ? over - 1.0 : 0.0);
      let g = xi / (1.0 + xi);
      g = g < VC.MIN ? VC.MIN : g;
      this.gp[k] = g * g * over;
      return g;
    }
    hop(s) { // Int32Array(256) in place: in, the next samples; out, the cleaned ones before them
      const { re, im, win, prev, ola } = this, F = VC.FFT, H = F / 2;
      let sound = 0;
      for (let i = 0; i < H; i++) {
        re[i] = prev[i] * win[i];
        re[H + i] = s[i] * win[H + i];
        prev[i] = s[i];
        if (s[i] > 1 || s[i] < -1) sound++;
      }
      im.fill(0);
      this.fft(1);
      if (sound > H / 2) this.learn();
      for (let k = 0; k < VC.BINS; k++) {
        const g = this.gain(k);
        re[k] *= g; im[k] *= g;
        if (k && k < H) { re[F - k] = re[k]; im[F - k] = -im[k]; }
      }
      this.fft(-1);
      for (let i = 0; i < H; i++) {
        let y = ola[i] + re[i] / F * win[i];
        ola[i] = re[H + i] / F * win[H + i];
        y = y > 32767.0 ? 32767.0 : y < -32768.0 ? -32768.0 : y;
        s[i] = rint(y);
      }
    }
  }

  class VoiceMix {
    constructor(rateMilliHz, micPct, gamePct, clean) {
      this.clean = clean ? new VoiceClean() : null;
      this.rate = BigInt(rateMilliHz);
      this.micQ = Math.trunc(VOICE.BASE_Q12 * Math.min(VOICE.MIC_MAX, Math.max(0, micPct)) / 100);
      this.gameQ = Math.trunc(4096 * Math.min(100, Math.max(0, gamePct)) / 100);
      this.at = 0;
      this.next = 0;
      this.started = false;
      this.last = 0;
      this.ring = new Int16Array(VOICE.RING);
      const w0 = 2.0 * Math.PI * VOICE.CUT_HZ / (rateMilliHz / 2000.0);
      const c = Math.cos(w0), alpha = Math.sin(w0) / (2.0 * 0.70710678), a0 = 1.0 + alpha;
      this.b0 = this.b2 = (1.0 + c) / 2.0 / a0;
      this.b1 = -(1.0 + c) / a0;
      this.a1 = -2.0 * c / a0;
      this.a2 = (1.0 - alpha) / a0;
      this.z1 = this.z2 = 0;
    }
    sampleAt(timeUs) { return Number(BigInt(timeUs) * this.rate / 1000000000n); }
    add(timeUs, pcm, div) {
      if (pcm.length > VOICE.MAX_IN || pcm.length % VOICE.HOP || div > 4) return;
      const at = this.sampleAt(timeUs);
      for (let i = 0; i < pcm.length; i += VOICE.HOP) this.hop(at + i * div, pcm.subarray(i, i + VOICE.HOP), div);
    }
    hop(due, pcm, div) {
      const n = VOICE.HOP;
      if (this.clean) due -= n * div; // what comes out of the filter is the hop before
      let d = due - this.next;
      if (!this.started || Math.abs(d) > VOICE.JUMP) {
        this.started = true;
        this.next = due;
        this.last = 0;
        if (this.clean) { this.clean.prev.fill(0); this.clean.ola.fill(0); }
        d = 0;
      }
      const out = n * div + Math.min(VOICE.STRETCH, Math.max(-VOICE.STRETCH, d));
      const inp = new Int32Array(n + 1);
      inp[0] = this.last;
      for (let i = 0; i < n; i++) {
        const x = pcm[i];
        let y = this.b0 * x + this.z1;
        this.z1 = this.b1 * x - this.a1 * y + this.z2;
        this.z2 = this.b2 * x - this.a2 * y;
        y = y > 32767.0 ? 32767.0 : y < -32768.0 ? -32768.0 : y;
        inp[i + 1] = rint(y);
      }
      if (this.clean) this.clean.hop(inp.subarray(1));
      this.last = inp[n];
      for (let k = 0; k < out; k++) {
        const q = this.next + k;
        if (q < this.at || q - this.at >= VOICE.RING) continue;
        const p = (k + 1) * n, f = p % out, i = (p - f) / out;
        const a = inp[i], b = i < n ? inp[i + 1] : a;
        this.ring[q % VOICE.RING] = a + Math.trunc((b - a) * f / out);
      }
      this.next += out;
    }
    run(s) { // Int16Array stereo, in place
      for (let i = 0; i < s.length; i += 2) {
        const at = this.at++ % VOICE.RING, m = (this.ring[at] * this.micQ) >> 12;
        this.ring[at] = 0;
        s[i] = voiceSoft(((s[i] * this.gameQ) >> 12) + m);
        s[i + 1] = voiceSoft(((s[i + 1] * this.gameQ) >> 12) + m);
      }
    }
    // samples of silence the game's sound (`placed` so far) needs before a voice record at timeUs
    due(placed, timeUs) {
      if (timeUs < VOICE.LAG_US) return 0;
      const to = this.sampleAt(timeUs - VOICE.LAG_US);
      return to >= placed + 160 ? to - placed : 0;
    }
  }

  function voiceSoft(x) {
    const m = x < 0 ? -x : x;
    if (m <= 24576) return x;
    const d = m - 24576, y = 24576 + Math.trunc(d * 8191 / (d + 8191));
    return x < 0 ? -y : y;
  }

  class Placer {
    constructor(rateMilliHz) {
      this.rate = BigInt(rateMilliHz);
      this.out = 0n; // samples placed so far
      this.lastUs = 0;
      this.started = false;
      this.catchingUp = false;
      this.conceal = 0;
    }
    due(timeUs) { return BigInt(timeUs) * this.rate / 1000000000n; }
    // samples of silence before this frame, or -1 to drop it; this.conceal: frames to fill in
    place(timeUs, frameSamples, harshJoin) {
      const due = this.due(timeUs);
      const n = BigInt(frameSamples);
      const ahead = n * BigInt(AUDIO_AHEAD_FRAMES);
      const runStart = !this.started || timeUs - this.lastUs > AUDIO_BREAK_US;
      this.started = true;
      this.lastUs = timeUs;
      this.conceal = 0;
      let silence = 0n;
      if (runStart || this.catchingUp) {
        if (due > this.out) silence = due - this.out;
        else if (this.out > due + ahead) {
          this.catchingUp = true;
          return -1;
        }
        this.catchingUp = false;
      } else if (this.out > due + ahead) {
        return -1;
      } else {
        while (this.conceal < AUDIO_CONCEAL_MAX &&
               (due > this.out + n * BigInt(AUDIO_BEHIND_FRAMES + this.conceal) ||
                (harshJoin && due * 100n > (this.out + n * BigInt(this.conceal)) * 100n + n * BigInt(AUDIO_BEHIND_HARSH_PCT)))) {
          this.conceal++;
        }
      }
      this.out += silence + n * BigInt(this.conceal) + n;
      return Number(silence);
    }
    padTo(timeUs) {
      const due = this.due(timeUs);
      return due > this.out ? Number(due - this.out) : 0;
    }
  }

  function iabs(v) { return v < 0 ? -v : v; }

  function joinHarsh(prev, next, n) {
    let inner = 0;
    for (let k = 1; k < n; k++) inner += iabs(next[2 * k] - next[2 * k - 2]) + iabs(next[2 * k + 1] - next[2 * k - 1]);
    const avg = inner / (2.0 * (n - 1)) + 1.0;
    let err = 0;
    for (let ch = 0; ch < 2; ch++) {
      const p1 = prev[2 * (n - 1) + ch], p2 = prev[2 * (n - 2) + ch];
      const c0 = next[ch], c1 = next[2 + ch];
      err += iabs(c0 - (2 * p1 - p2)) + iabs(p1 - (2 * c0 - c1));
    }
    return err / 4.0 / avg > 4.0;
  }

  function pingpong(i, n) {
    const q = i % (2 * n);
    return q < n ? n - 1 - q : q - n;
  }

  function conceal(prev, next, n, frames) {
    const len = n * frames;
    const out = new Int16Array(len * 2);
    for (let j = 0; j < len; j++) {
      const w = 0.5 - 0.5 * Math.cos(3.14159265358979323846 * (j + 0.5) / len);
      const a = pingpong(j, n), b = n - 1 - pingpong(len - 1 - j, n);
      for (let ch = 0; ch < 2; ch++) {
        const v = (1.0 - w) * prev[2 * a + ch] + w * next[2 * b + ch];
        out[2 * j + ch] = Math.trunc(v < 0 ? v - 0.5 : v + 0.5);
      }
    }
    return out;
  }

  // audio_place.h: soft edges around silence (audio_tail, audio_fade_in)
  const AUDIO_EDGE_FADE = 80;

  function tail(prev, n, silence) {
    const len = silence < n ? silence : n;
    const out = new Int16Array(len * 2);
    for (let j = 0; j < len; j++) {
      const w = 0.5 + 0.5 * Math.cos(3.14159265358979323846 * (j + 0.5) / len);
      const a = pingpong(j, n);
      for (let ch = 0; ch < 2; ch++) {
        const v = w * prev[2 * a + ch];
        out[2 * j + ch] = Math.trunc(v < 0 ? v - 0.5 : v + 0.5);
      }
    }
    return out;
  }

  function fadeIn(frame, n) {
    const len = n < AUDIO_EDGE_FADE ? n : AUDIO_EDGE_FADE;
    for (let j = 0; j < len; j++) {
      const w = 0.5 - 0.5 * Math.cos(3.14159265358979323846 * (j + 0.5) / len);
      for (let ch = 0; ch < 2; ch++) {
        const v = w * frame[2 * j + ch];
        frame[2 * j + ch] = Math.trunc(v < 0 ? v - 0.5 : v + 0.5);
      }
    }
  }

  /* ------------------------------------------------------------ converter */

  // r3d_format.h r3d_time_damaged: a time more than 10 s after the latest one and past the end record's
  const TIME_JUMP_US = 10000000;
  function timeDamaged(timeUs, latestUs, endUs) {
    return endUs > 0 && timeUs > latestUs && timeUs - latestUs > TIME_JUMP_US && timeUs > endUs + 1000000;
  }

  class Converter {
    constructor(cb, opt) {
      this.cb = cb;
      this.vfr = !!(opt && opt.vfr);
      this.eqOn = !(opt && opt.eq === false);
      // volumes in a recording with a voice, percent (voice_mix.h)
      this.micPct = opt && opt.mic !== undefined ? opt.mic : VOICE.MIC_PCT;
      this.cleanOn = !(opt && opt.clean === false); // the voice's noise filter (voice_clean.h)
      this.gamePct = opt && opt.game !== undefined ? opt.game : VOICE.GAME_PCT;
      this.dirty = 4;        // vfr: screens changed since the last frame, bits 1 top, 2 bottom, 4 buttons (time 0: a frame)
      this.dirtySince = 0;   // ... first at this time (us)
      this.buf = new Uint8Array(1 << 20);
      this.len = 0;   // bytes in buf
      this.pos = 0;   // parsed up to
      this.hdr = null;
      this.done = false;
      this.emitted = 0;
      this.lastUs = 0;
      this.endUs = 0;        // the end record's time (the recording's length)
      // opt.endUs: that time known before (a closed recording's length): a record far past it has a
      // damaged time (r3d_format.h r3d_time_damaged); latestUs: the latest time read
      this.knownEndUs = (opt && opt.endUs) || 0;
      this.latestUs = 0;
      this.damaged = 0;
      this.lastFrameUs = 0;  // vfr: the last frame's time
      this.lastWritten = null;
      // button presses (R3DI): InputTrack of web/inputs.js when it is loaded; inputsOn: the overlay is drawn
      const I = typeof R3DInputs !== 'undefined' ? R3DInputs : (typeof require === 'function' ? require('./inputs.js') : null);
      this.inputs = I ? new I.InputTrack() : null;
      this.inputsOn = !!(opt && opt.inputs);
    }

    push(chunk) {
      if (this.done) return;
      if (this.len + chunk.length > this.buf.length && this.pos > 0) { // drop what is parsed
        this.buf.copyWithin(0, this.pos, this.len);
        this.len -= this.pos;
        this.pos = 0;
      }
      if (this.len + chunk.length > this.buf.length) {
        const nb = new Uint8Array(Math.max(this.buf.length * 2, this.len + chunk.length));
        nb.set(this.buf.subarray(0, this.len));
        this.buf = nb;
      }
      this.buf.set(chunk, this.len);
      this.len += chunk.length;
      this.parse();
    }

    parse() {
      const dv = () => new DataView(this.buf.buffer, this.buf.byteOffset);
      if (!this.hdr) {
        if (this.len < 32) return;
        const d = dv();
        if (d.getUint32(0, true) !== M.FILE) {
          this.done = true;
          throw new Error('not a .r3d file');
        }
        this.start(d);
        this.pos = 32;
      }
      while (!this.done && this.len - this.pos >= 16) {
        const d = dv(), p = this.pos;
        const h = {
          magic: d.getUint32(p, true), len: d.getUint32(p + 4, true), timeUs: d.getUint32(p + 8, true),
          screen: d.getUint8(p + 12), srcFormat: d.getUint8(p + 13), cols: d.getUint16(p + 14, true),
        };
        // the end record's time is the recording's length (a still, silent tail included, as prep.c reads it)
        if (h.magic === M.END) { if (h.timeUs > this.endUs) this.endUs = h.timeUs; this.done = true; break; }
        const delta = h.magic === M.XFRAME || h.magic === M.YFRAME || h.magic === M.HFRAME || h.magic === M.QFRAME ||
          h.magic === M.CFRAME || h.magic === M.DFRAME;
        const known = delta || h.magic === M.FRAME || h.magic === M.PAD || h.magic === M.AUDIO || h.magic === M.DSPMEM ||
          h.magic === M.INPUT || h.magic === M.VOICE;
        // the end of a cut-off file; a newer record type is stepped over
        if (!known && !skippable(h.magic, h.len)) { this.done = true; break; }
        const stored = delta ? (h.len + 15) & ~15 : h.len;
        if (h.magic === M.AUDIO && (h.len < h.cols * 4 || h.len > 4096)) { this.done = true; break; }
        if (h.magic === M.INPUT && (h.len < h.cols * 8 || h.cols > 64 || (h.len & 15))) { this.done = true; break; }
        if (h.magic === M.VOICE && (h.len < h.cols * 2 || h.cols > VOICE.MAX_IN || (h.len & 15))) { this.done = true; break; }
        if (this.len - p - 16 < stored) return; // wait for the rest
        if (h.magic !== M.PAD && h.magic !== M.DSPMEM && timeDamaged(h.timeUs, this.latestUs, this.knownEndUs)) {
          this.damaged++;
          if (!delta && h.magic !== M.FRAME) { this.pos = p + 16 + stored; continue; } // sound, voice, buttons: left out
          h.timeUs = this.latestUs; // a frame stays: the next ones change its picture
        }
        if (h.magic !== M.PAD && h.magic !== M.DSPMEM && h.timeUs > this.latestUs) this.latestUs = h.timeUs;
        if (h.magic === M.INPUT) this.input(h, this.buf.subarray(p + 16, p + 16 + h.len));
        else if (h.magic === M.VOICE) this.voice(h, this.buf.subarray(p + 16, p + 16 + h.len));
        else if (known && h.magic !== M.PAD && h.magic !== M.DSPMEM) this.record(h, this.buf.subarray(p + 16, p + 16 + h.len));
        this.pos = p + 16 + stored;
      }
    }

    start(d) {
      const version = d.getUint32(4, true), mode = d.getUint8(17), fps0 = d.getUint8(18);
      const audioRate = version >= 4 ? d.getUint32(20, true) : 0;
      let fps = version >= 3 && fps0 ? fps0 : 30;
      if (fps === 0 || fps > 60) fps = 30;
      const bottomOnly = mode === MODE_FULL_BOTTOM; // 400 x 240, the bottom screen centred
      const both = mode !== MODE_FULL_TOP && !bottomOnly;
      const inputs = (d.getUint8(19) & FILE_INPUT) !== 0;
      const voice = audioRate !== 0 && (d.getUint8(19) & FILE_VOICE) !== 0;
      const mainBottom = both && (d.getUint8(19) & FILE_MAIN_BOTTOM) !== 0;
      // the constant-rate grid: frame k at floor(k * perNum / perDen) us. The console captures on its
      // refreshes (59.83 Hz, every second one at 30 fps), so a whole number of refreshes a frame, as
      // tools/r3dconv does without an fps asked for (on a 30-a-second grid a frame repeated every ~12 s)
      const refreshes = 60 % fps === 0 ? 60 / fps : 0;
      const perNum = refreshes ? REFRESH_US * refreshes : 1000000, perDen = refreshes ? 1 : fps;
      this.hdr = { fps, rate: 1e6 * perDen / perNum, perNum, perDen, both, bottomOnly, mainBottom, inputs, voice, audio: audioRate !== 0,
        audioRate: audioRate || AUDIO_RATE_MHZ, width: 400, height: both ? 480 : 240 };
      this.scr = [
        { cols: 400, px: new Uint16Array(400 * 240), needKey: true, seen: false, ox: 0, oy: 0, shown: !bottomOnly },
        { cols: 320, px: new Uint16Array(320 * 240), needKey: true, seen: false, ox: 40, oy: both ? 240 : 0, shown: both || bottomOnly },
      ];
      this.rgba = new Uint8ClampedArray(400 * this.hdr.height * 4);
      for (let i = 3; i < this.rgba.length; i += 4) this.rgba[i] = 255;
      this.placer = new Placer(this.hdr.audioRate);
      this.eq = new Eq(this.hdr.audioRate / 1000.0);
      this.mix = voice && this.micPct > 0 ? new VoiceMix(   // 0: the voice left out, the game's sound as recorded
        this.hdr.audioRate, this.micPct, this.gamePct, this.cleanOn) : null;
      this.audioSamples = 0;
      this.picture = 0;
      this.cb.onHeader && this.cb.onHeader(this.hdr);
    }

    putScreen(s) {
      if (!s.seen || !s.shown) return;
      const out = this.rgba, rows = 240;
      for (let y = 0; y < rows; y++) {
        let o = ((s.oy + y) * 400 + s.ox) * 4;
        for (let x = 0; x < s.cols; x++, o += 4) {
          const v = s.px[x * rows + (rows - 1 - y)]; // column-major, word 0 = bottom row
          out[o] = ((v >> 11) & 0x1f) * 255 / 31 | 0;
          out[o + 1] = ((v >> 5) & 0x3f) * 255 / 63 | 0;
          out[o + 2] = (v & 0x1f) * 255 / 31 | 0;
        }
      }
      this.picture++;
    }

    record(h, payload) {
      if (h.magic === M.AUDIO) return this.audio(h, payload);
      const sc = h.screen & 0x3f;
      if (sc > 1 || h.len > 400 * 240 * 2 + 4096 + 16) { this.done = true; return; }
      const s = this.scr[sc];
      if (h.cols !== s.cols) return;
      // frames up to this record's time, with the pictures so far
      if (this.vfr) {
        // the main screen sets the pace (prep.c SECOND_WAIT_MS): a frame's time is its main screen's change,
        // which it shares with the other screen's change up to 600 / fps ms after; the other screen
        // alone waits up to a frame for the main one. A screen changing again sends its picture first.
        // A main screen's frame takes a waiting change of the other screen along (stored after the
        // main one's frame of the same refresh, it would be a frame of its own, 1 ms long).
        const mainRec = (1 << sc) & this.mainBits();
        const mainDirty = this.dirty & this.mainBits();
        if (this.dirty && (this.dirty & (1 << sc) || ((mainRec ? mainDirty : true) && h.timeUs >= this.dirtySince + this.waitUs())))
          this.emitVfr();
      } else {
        while (this.gridUs(this.emitted) < h.timeUs) {
          this.cb.onFrame && this.cb.onFrame(this.rgba, this.emitted, this.picture);
          this.emitted++;
        }
      }
      if (h.timeUs > this.lastUs) this.lastUs = h.timeUs;
      const key = (h.screen & SCREEN_KEY) !== 0;
      let ok;
      if (h.magic === M.FRAME) {
        ok = h.len >= s.px.length * 2;
        if (ok) for (let i = 0; i < s.px.length; i++) s.px[i] = payload[2 * i] | (payload[2 * i + 1] << 8);
      } else if (!key && s.needKey) {
        return; // waiting for a keyframe after a damaged frame
      } else if (h.magic === M.YFRAME) {
        ok = xr32Decode(payload, s.px, key);
      } else if (h.magic === M.HFRAME) {
        ok = huffXr32Decode(payload, s.px, key);
      } else if (h.magic === M.QFRAME) {
        ok = q565Decode(payload, s.px);
      } else if (h.magic === M.DFRAME) {
        ok = !key && c420Decode(payload, s.px, s.cols, true);
      } else if (h.magic === M.CFRAME) {
        ok = c420Decode(payload, s.px, s.px.length / 240);
      } else {
        ok = false; // XOR-RLE: bench recordings only
      }
      if (!ok) { s.needKey = true; return; }
      s.needKey = false;
      s.seen = true;
      this.putScreen(s);
      const main = (1 << sc) & this.mainBits();
      // (the other screen's change stored after a frame already out takes the next frame's time: as old
      // as that frame or older, it would make a frame 1 ms long)
      if (main ? !(this.dirty & this.mainBits()) : !this.dirty)
        this.dirtySince = main || !this.emitted || h.timeUs > this.lastFrameUs ? h.timeUs : this.lastFrameUs + 1e6 / this.hdr.fps;
      this.dirty |= 1 << sc;
    }

    gridUs(k) { return Math.floor(k * this.hdr.perNum / this.hdr.perDen); }

    // the main screen: the bottom one alone, or by main_screen=bottom (r3d_format.h R3D_FILE_MAIN_BOTTOM); the buttons (4)
    // wait like the second screen
    mainBits() { return this.hdr.bottomOnly || this.hdr.mainBottom ? 2 : 1; }
    waitUs() { return (this.dirty & this.mainBits() ? 600000 : 1000000) / this.hdr.fps; }

    // button presses: kept for the overlay (web/inputs.js); with it on, a change is a new frame too
    input(h, payload) {
      if (!this.inputs) return;
      const first = this.inputs.list.length;
      this.inputs.add(h.timeUs, h.cols, payload);
      if (!this.inputsOn || !this.vfr) return;
      for (let i = first; i < this.inputs.list.length; i++) {
        const t = this.inputs.list[i].us;
        // the buttons go with the next frame of the game (they would cut its 33 ms into 22 + 11 with frames
        // of their own); stored in batches, out of time order with the frames: they never send a frame out
        if (!this.dirty) this.dirtySince = Math.max(t, this.lastFrameUs + 1e6 / this.hdr.fps);
        this.dirty |= 4;
      }
    }

    emitVfr() {
      // a frame's time never goes back: the recorder stamps a frame with its swap's refresh, which can be
      // before a frame of the other screen already out (the MP4 muxer refused the file: "Timestamps must
      // be monotonically increasing", O3DS 2026-11-30); 1 ms on at least, so no two frames share a time
      const t = this.emitted && this.dirtySince < this.lastFrameUs + 1000 ? this.lastFrameUs + 1000 : this.dirtySince;
      this.cb.onFrame && this.cb.onFrame(this.rgba, this.emitted, this.picture, t);
      this.lastFrameUs = t;
      this.emitted++;
      this.dirty = 0;
    }

    audio(h, payload) {
      const bytes = h.cols * 4;
      if (h.len >= bytes + 16) {
        const flags = payload[bytes + 6] | (payload[bytes + 7] << 8);
        if (flags & AUDIO_RAW) return;
      }
      if (h.cols !== 160 || !this.hdr.audio) return;
      const pcm = new Int16Array(320);
      for (let i = 0; i < 320; i++) pcm[i] = (payload[2 * i] | (payload[2 * i + 1] << 8)) << 16 >> 16;
      const harsh = this.lastWritten !== null && joinHarsh(this.lastWritten, pcm, 160);
      const silence = this.placer.place(h.timeUs, 160, harsh);
      if (silence < 0) return;
      let t = 0;
      if (silence > 0 && this.lastWritten !== null) {
        const fade = tail(this.lastWritten, 160, silence);
        t = fade.length / 2;
        this.out(fade);
      }
      this.silence(silence - t);
      if (this.placer.conceal) {
        const fill = conceal(this.lastWritten !== null ? this.lastWritten : pcm, pcm, 160, this.placer.conceal);
        this.out(fill);
      }
      const frame = pcm.slice(); // pcm stays unfiltered for the next join and fill
      if (silence > 0) fadeIn(frame, 160);
      this.out(frame);
      this.lastWritten = pcm;
    }

    // a voice record waits in the mix for the game's sound, which gets silence when it has none
    voice(h, payload) {
      if (!this.mix) return;
      const pad = this.mix.due(Number(this.placer.out), h.timeUs);
      if (pad) {
        let t = 0;
        if (this.lastWritten !== null) {
          const fade = tail(this.lastWritten, 160, pad);
          t = fade.length / 2;
          this.out(fade);
        }
        this.silence(pad - t);
        this.placer.out += BigInt(pad);
        this.lastWritten = null;
      }
      const pcm = new Int16Array(h.cols);
      for (let i = 0; i < h.cols; i++) pcm[i] = (payload[2 * i] | (payload[2 * i + 1] << 8)) << 16 >> 16;
      this.mix.add(h.timeUs, pcm, h.srcFormat + 1);
    }

    out(s) {
      if (this.eqOn) this.eq.run(s);
      if (this.mix) this.mix.run(s);
      this.audioSamples += s.length / 2;
      this.cb.onAudio && this.cb.onAudio(s);
    }

    silence(n) {
      while (n > 0) { // zeros too: the filter's tail continues into the silence
        const k = n > 1024 ? 1024 : n;
        this.out(new Int16Array(k * 2));
        n -= k;
      }
    }

    finish() {
      this.done = true;
      if (!this.hdr) return;
      if (this.vfr && this.dirty) this.emitVfr();
      const endUs = Math.max(this.lastUs, this.endUs || 0);
      const frameUs = 1000000 / this.hdr.fps;
      if (this.vfr) { // the last picture held to the end: one more frame near it
        if (this.emitted && endUs - frameUs > (this.lastFrameUs || 0) + frameUs) {
          this.cb.onFrame && this.cb.onFrame(this.rgba, this.emitted, this.picture, endUs - frameUs);
          this.emitted++;
        }
      } else {
        while (this.emitted && this.gridUs(this.emitted) < endUs) {
          this.cb.onFrame && this.cb.onFrame(this.rgba, this.emitted, this.picture);
          this.emitted++;
        }
      }
      if (this.hdr.audio) this.silence(this.placer.padTo(endUs));
      this.cb.onEnd && this.cb.onEnd({ frames: this.emitted, seconds: endUs / 1e6, audioSamples: this.audioSamples });
    }
  }

  // The recording's length (us) without decoding it: the end record in the file's last 32 bytes, or
  // else (a cut-off file) the last record's time, walking the headers. read(off, len) -> Uint8Array.
  async function probeLength(size, read) {
    if (size >= 64) {
      const t = await read(size - 32, 32), d = new DataView(t.buffer, t.byteOffset, t.length);
      if (d.getUint32(0, true) === M.END) return d.getUint32(8, true);
    }
    const CH = 8 << 20;
    let off = 32, last = 0, buf = new Uint8Array(0), bufOff = 32;
    while (off + 16 <= size) {
      if (off + 16 > bufOff + buf.length) { // the next header is past what was read
        bufOff = off;
        buf = await read(off, Math.min(CH, size - off));
        if (buf.length < 16) break;
      }
      const d = new DataView(buf.buffer, buf.byteOffset + (off - bufOff), 16);
      const magic = d.getUint32(0, true), len = d.getUint32(4, true), timeUs = d.getUint32(8, true);
      if (magic === M.END) return timeUs;
      const delta = magic === M.XFRAME || magic === M.YFRAME || magic === M.HFRAME || magic === M.QFRAME || magic === M.CFRAME || magic === M.DFRAME;
      const known = delta || magic === M.FRAME || magic === M.PAD || magic === M.AUDIO || magic === M.DSPMEM || magic === M.INPUT || magic === M.VOICE;
      if (!known && !skippable(magic, len)) break;
      if (len > (16 << 20)) break;
      if (magic !== M.PAD && timeUs > last) last = timeUs;
      off += 16 + (delta ? (len + 15) & ~15 : len);
    }
    return last;
  }

  // A closed recording's length (us) from its end record (the file's last 32 bytes); 0: not closed.
  async function probeEnd(size, read) {
    if (size < 64) return 0;
    const t = await read(size - 32, 32), d = new DataView(t.buffer, t.byteOffset, t.length);
    return t.length === 32 && d.getUint32(0, true) === M.END && d.getUint32(4, true) === 16 ? d.getUint32(8, true) : 0;
  }

  root.R3D = { Converter, xr32Decode, probeLength, probeEnd, VOICE };
  if (typeof module !== 'undefined') module.exports = root.R3D;
})(typeof globalThis !== 'undefined' ? globalThis : this);
