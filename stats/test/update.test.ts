import { SELF } from "cloudflare:test";
import { describe, expect, it } from "vitest";
import { env } from "cloudflare:workers";
import { recordUpstream } from "../src/index";
import { fileResponse, manifestResponse, manifestVersion, RELEASES, type Fetcher, type UpstreamError } from "../src/update";

const MANIFEST = "version=1.7.0\ncia=8352704 " + "a".repeat(64) + "\nnotes.en=One|Two\n";
const SIG = "0f".repeat(64);

function fake(status: number, body = "data", headers: Record<string, string> = {}) {
  const calls: { url: string; init: RequestInit }[] = [];
  const fetcher: Fetcher = async (url, init) => {
    calls.push({ url, init });
    return new Response(body, { status, headers });
  };
  return { calls, fetcher };
}

describe("manifest", () => {
  it("reads the version line", () => {
    expect(manifestVersion(MANIFEST)).toBe("1.7.0");
    expect(manifestVersion("")).toBe("");
    expect(manifestVersion("version=1.7\n")).toBe("");
  });

  it("serves the manifest with its signature", async () => {
    const r = manifestResponse(MANIFEST, SIG + "\n");
    expect(r.status).toBe(200);
    expect(r.headers.get("X-Sig")).toBe(SIG);
    expect(await r.text()).toBe(MANIFEST);
  });

  it("is 404 without a manifest or a signature", () => {
    expect(manifestResponse("", "").status).toBe(404);
    expect(manifestResponse(MANIFEST, "").status).toBe(404);
    expect(manifestResponse(MANIFEST, "zz").status).toBe(404);
  });

  it("the deployed Worker answers /v1/update (404 until a release is signed)", async () => {
    const r = await SELF.fetch("https://stats.example/v1/update");
    expect([200, 404]).toContain(r.status);
    await r.body?.cancel();
    expect((await SELF.fetch("https://stats.example/v1/update", { method: "POST" })).status).toBe(405);
  });
});

describe("file", () => {
  it("caches verified full bytes and resumes via Range without another upstream request", async () => {
    const cache = await caches.open("checked-release");
    const pending: Promise<void>[] = [];
    const opts = { cache, waitUntil: (p: Promise<void>) => pending.push(p) };
    const manifest = "version=1.7.0\ncia=3 ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n";
    const path = "/v1/update/1.7.0/cia";
    const req = new Request("https://x/");
    const bad = fake(200, "abd", { "Content-Length": "3" });
    const good = fake(200, "abc", { "Content-Length": "3" });
    await (await fileResponse(path, req, manifest, bad.fetcher, opts))!.arrayBuffer();
    await Promise.all(pending);
    expect(await (await fileResponse(path, req, manifest, good.fetcher, opts))!.text()).toBe("abc");
    await Promise.all(pending);
    expect(await (await fileResponse(path, req, manifest, good.fetcher, opts))!.text()).toBe("abc");
    const tail = new Request(req.url, { headers: { Range: "bytes=1-" } });
    const r = await fileResponse(path, tail, manifest, good.fetcher, opts);
    expect(r!.status).toBe(206);
    expect(await r!.text()).toBe("bc");
    expect(good.calls).toHaveLength(1);
  });
  it("passes the release file through", async () => {
    const { calls, fetcher } = fake(200, "cia bytes", { "Content-Length": "9", "Accept-Ranges": "bytes" });
    const r = await fileResponse("/v1/update/1.7.0/cia", new Request("https://x/"), MANIFEST, fetcher);
    expect(r!.status).toBe(200);
    expect(await r!.text()).toBe("cia bytes");
    expect(r!.headers.get("Accept-Ranges")).toBe("bytes");
    expect(calls[0].url).toBe(`${RELEASES}/v1.7.0/3ds-recorder.cia`);
  });

  it("passes Range on and a 206 back", async () => {
    const { calls, fetcher } = fake(206, "tail", { "Content-Range": "bytes 100-103/104" });
    const req = new Request("https://x/", { headers: { Range: "bytes=100-" } });
    const r = await fileResponse("/v1/update/1.7.0/3dsx", req, MANIFEST, fetcher);
    expect(r!.status).toBe(206);
    expect(r!.headers.get("Content-Range")).toBe("bytes 100-103/104");
    expect(new Headers(calls[0].init.headers).get("Range")).toBe("bytes=100-");
    expect(calls[0].url).toBe(`${RELEASES}/v1.7.0/3ds-recorder.3dsx`);
  });

  it("only the manifest's version: not an open proxy", async () => {
    const { calls, fetcher } = fake(200);
    expect((await fileResponse("/v1/update/1.6.0/cia", new Request("https://x/"), MANIFEST, fetcher))!.status).toBe(404);
    expect((await fileResponse("/v1/update/1.7.0/cia", new Request("https://x/"), "", fetcher))!.status).toBe(404);
    expect(await fileResponse("/v1/update/1.7.0/zip", new Request("https://x/"), MANIFEST, fetcher)).toBeNull();
    expect(await fileResponse("/v1/update/../x/cia", new Request("https://x/"), MANIFEST, fetcher)).toBeNull();
    expect(calls.length).toBe(0);
  });

  it("an upstream error twice is a 502, tried once more and recorded", async () => {
    const { calls, fetcher } = fake(404);
    const rows: UpstreamError[] = [];
    const r = await fileResponse("/v1/update/1.7.0/cia", new Request("https://x/"), MANIFEST, fetcher, {
      retryDelayMs: 0,
      record: (e) => rows.push(e),
    });
    expect(r!.status).toBe(502);
    expect(calls.length).toBe(2);
    expect(rows).toEqual([{ version: "1.7.0", ext: "cia", range: false, status1: 404, status2: 404 }]);
  });

  it("a 5xx then a 206: the console gets its piece, the first answer is recorded", async () => {
    const answers = [502, 206];
    const calls: RequestInit[] = [];
    const fetcher: Fetcher = async (_url, init) => {
      calls.push(init);
      const status = answers.shift()!;
      return new Response(status === 206 ? "tail" : "bad", { status, headers: { "Content-Range": "bytes 4-7/8" } });
    };
    const rows: UpstreamError[] = [];
    const req = new Request("https://x/", { headers: { Range: "bytes=4-" } });
    const r = await fileResponse("/v1/update/1.7.0/3dsx", req, MANIFEST, fetcher, { retryDelayMs: 0, record: (e) => rows.push(e) });
    expect(r!.status).toBe(206);
    expect(await r!.text()).toBe("tail");
    expect(new Headers(calls[1].headers).get("Range")).toBe("bytes=4-");
    expect(rows).toEqual([{ version: "1.7.0", ext: "3dsx", range: true, status1: 502, status2: 206 }]);
  });

  it("no answer at all (a network error) is status 0, then a 502", async () => {
    const fetcher: Fetcher = async () => {
      throw new Error("network");
    };
    const rows: UpstreamError[] = [];
    const r = await fileResponse("/v1/update/1.7.0/cia", new Request("https://x/"), MANIFEST, fetcher, { retryDelayMs: 0, record: (e) => rows.push(e) });
    expect(r!.status).toBe(502);
    expect(rows[0]).toMatchObject({ status1: 0, status2: 0 });
  });

  it("a 416 and a 200 are not retried nor recorded", async () => {
    for (const status of [416, 200]) {
      const { calls, fetcher } = fake(status);
      const rows: UpstreamError[] = [];
      const r = await fileResponse("/v1/update/1.7.0/cia", new Request("https://x/"), MANIFEST, fetcher, { record: (e) => rows.push(e) });
      expect(r!.status).toBe(status);
      await r!.body?.cancel();
      expect(calls.length).toBe(1);
      expect(rows.length).toBe(0);
    }
  });

  it("the record lands in upstream_errors", async () => {
    await recordUpstream(env.DB, { version: "1.7.0", ext: "cia", range: true, status1: 503, status2: 206 });
    const row = await env.DB.prepare("SELECT version, ext, range, status1, status2 FROM upstream_errors ORDER BY id DESC").first();
    expect(row).toEqual({ version: "1.7.0", ext: "cia", range: 1, status1: 503, status2: 206 });
  });

  it("unknown update paths are 404 on the Worker", async () => {
    const r = await SELF.fetch("https://stats.example/v1/update/1.0.0/exe");
    expect(r.status).toBe(404);
  });
});
