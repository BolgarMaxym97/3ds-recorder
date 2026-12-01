// A file into the page in order: from the console in parallel ranged pieces (Download) or from the
// disk (FileSource, local mode). Each hands its bytes to feed() a piece at a time (web/app.js).
(function (root) {
  'use strict';

  const CHUNK = 512 << 10;      // bytes per request (~1-2 s each on the 3DS Wi-Fi: progress moves)
  const PARALLEL = 3;           // requests at once (+15-25% on the 3DS Wi-Fi)
  const STALL_MS = 20000;       // a request with no byte for this long is asked again (weak signal)
  const FEED = 128 << 10;       // bytes handed to the decoder at a time (bounds the frames in flight)
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  const why = (e) => (e && (e.name ? e.name + ': ' : '') + (e.message || '')) || String(e);
  let report = () => {};   // a line for the console's app.log (setLog: web/app.js report)

  // Pieces of the file in parallel, handed on in order. feed(u8) may wait (the consumer is behind).
  class Download {
    constructor(url, size, feed, progress) {
      this.url = url; this.size = size; this.feed = feed; this.progress = progress;
      this.next = 0;          // next offset to request
      this.fed = 0;           // handed on up to here
      this.got = 0;           // bytes received
      this.ready = new Map(); // offset -> data, received out of order
      this.redo = [];         // offsets whose request failed
      this.t0 = performance.now();
      this.feeding = Promise.resolve();
    }
    async run() {
      this.error = null;
      const workers = [];
      for (let i = 0; i < PARALLEL; i++) workers.push(this.worker());
      await Promise.all(workers);
      await this.feeding;
      if (this.error) throw this.error;
    }
    async worker() {
      while (!this.error) {
        let off;
        if (this.redo.length) off = this.redo.shift();
        else if (this.next < this.size) { off = this.next; this.next += CHUNK; }
        else return;
        // not too far ahead of what has been handed on
        while (!this.error && off - this.fed > CHUNK * (PARALLEL + 3)) await sleep(50);
        try {
          const data = await this.fetch(off, Math.min(off + CHUNK, this.size) - 1);
          this.ready.set(off, data);
          this.drain();
        } catch (e) {
          this.redo.push(off);
          this.error = e;
        }
      }
    }
    // Bytes a..b. With a weak signal a request can stall: it is given up after STALL_MS without
    // a single byte (not after a fixed time: slow is fine) and asked again from where it stopped.
    async fetch(a, b) {
      const out = new Uint8Array(b - a + 1);
      let have = 0, lastErr, fails = 0;
      while (have < out.length) {
        const ctl = new AbortController();
        let timer = setTimeout(() => ctl.abort(), STALL_MS);
        const moved = () => { clearTimeout(timer); timer = setTimeout(() => ctl.abort(), STALL_MS); };
        const before = have;
        try {
          const r = await fetch(this.url, { headers: { Range: `bytes=${a + have}-${b}` }, signal: ctl.signal, cache: 'no-store' });
          if (r.status === 404 || r.status === 403) { const e = new Error(String(r.status)); e.notFound = true; throw e; }
          if (r.status !== 206 && r.status !== 200) throw new Error('HTTP ' + r.status);
          if (r.body && r.body.getReader) {
            const rd = r.body.getReader();
            for (;;) {
              const { done, value } = await rd.read();
              if (done) break;
              moved();
              if (have + value.length > out.length) throw new Error('long read');
              out.set(value, have);
              have += value.length;
              this.count(value.length);
            }
          } else {
            const buf = new Uint8Array(await r.arrayBuffer());
            if (have + buf.length > out.length) throw new Error('long read');
            out.set(buf, have);
            have += buf.length;
            this.count(buf.length);
          }
          if (have < out.length) throw new Error('short read');
        } catch (e) {
          if (e.notFound) throw e;
          lastErr = e;
          fails = have > before ? 0 : fails + 1; // progress resets the count: only a dead link gives up
          report(`retry ${this.url.split('/').pop()} @${a + have} (${have - before} B moved): ${why(e)}, fail ${fails}`);
          if (fails >= 30 || this.error) throw lastErr; // ~2 min without a byte (a lid closed a while)
          await sleep(Math.min(1000 * fails, 5000)); // the console may be busy (503) or the signal weak
        } finally {
          clearTimeout(timer);
        }
      }
      return out;
    }
    count(n) {
      this.got += n;
      this.progress(this.got, this.size, this.got / ((performance.now() - this.t0) / 1000));
    }
    drain() {
      this.feeding = this.feeding.then(async () => {
        while (this.ready.has(this.fed)) {
          const d = this.ready.get(this.fed);
          this.ready.delete(this.fed);
          for (let p = 0; p < d.length; p += FEED) await this.feed(d.subarray(p, p + FEED));
          this.fed += d.length;
        }
      });
    }
  }

  // Local mode: the same interface as Download, the bytes read from a File in order.
  class FileSource {
    constructor(file, feed, progress, stop) {
      this.file = file; this.feed = feed; this.progress = progress; this.stop = stop || (() => false);
      this.got = 0;
      this.t0 = performance.now();
    }
    async run() {
      const size = this.file.size;
      for (let off = 0; off < size && !this.stop(); off += CHUNK) {
        const d = new Uint8Array(await this.file.slice(off, Math.min(off + CHUNK, size)).arrayBuffer());
        for (let p = 0; p < d.length; p += FEED) await this.feed(d.subarray(p, p + FEED));
        this.got += d.length;
        this.progress(this.got, size, this.got / ((performance.now() - this.t0) / 1000));
      }
    }
  }

  root.R3DDownload = { Download, FileSource, setLog: (fn) => { report = fn; } };
  if (typeof module !== 'undefined') module.exports = root.R3DDownload;
})(typeof globalThis !== 'undefined' ? globalThis : this);
