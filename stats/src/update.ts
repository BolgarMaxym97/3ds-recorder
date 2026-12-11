// In-app update (app/source/update.c).
//
// GET /v1/update                          - the signed manifest: text, the signature in X-Sig; 404 when
//                                           there is none yet
// GET /v1/update/<version>/<cia|3dsx>     - that release's file from GitHub, passed through (Range
//                                           too); 404 for a version the manifest does not name
//
// The manifest is signed on the maintainer's Mac (scripts/update-manifest.mjs), never here: the
// Worker holds no key, so a Worker that served something else could not make the app take it. The
// app checks the signature and then each file's sha256 from the manifest. The files go through the
// Worker because the console's TLS does not get through to GitHub (nor to workers.dev: plain HTTP).

export const RELEASES = "https://github.com/BolgarMaxym97/3ds-recorder/releases/download";
const FILE_PATH = /^\/v1\/update\/(\d+\.\d+\.\d+)\/(cia|3dsx)$/;

export type Fetcher = (url: string, init: RequestInit) => Promise<Response>;

/** The version line of a manifest, "" when there is none. */
export function manifestVersion(manifest: string): string {
  return /^version=(\d+\.\d+\.\d+)\s*$/m.exec(manifest)?.[1] ?? "";
}

export function manifestResponse(manifest: string, sig: string): Response {
  if (!manifestVersion(manifest) || !/^[0-9a-f]{128}$/.test(sig.trim())) return new Response(null, { status: 404 });
  return new Response(manifest, {
    headers: { "Content-Type": "text/plain; charset=utf-8", "X-Sig": sig.trim(), "Cache-Control": "no-store" },
  });
}

/** What GitHub answered when a file request went wrong: a row of upstream_errors (no client data). */
export interface UpstreamError {
  version: string;
  ext: string;
  range: boolean;
  status1: number; // the first answer; 0: no answer (a network error)
  status2: number; // the retry's answer, as above
}

export interface FileOptions {
  releases?: string;
  retryDelayMs?: number; // before the one retry
  record?: (e: UpstreamError) => void;
}

const RETRY_DELAY_MS = 500;

// GitHub's CDN sometimes answers a 5xx (or a 404 right after a release is published) where a moment
// later the same request works: 16 of 134 downloads of 2.0.3 got a 502 here, all fine when the
// console asked again (D1, 2026-12-09). So one retry, and a record of both answers.
async function fetchStatus(fetcher: Fetcher, url: string, init: RequestInit): Promise<Response | number> {
  try {
    const r = await fetcher(url, init);
    if (r.status === 200 || r.status === 206 || r.status === 416) return r;
    await r.body?.cancel();
    return r.status;
  } catch {
    return 0;
  }
}

/** null: not an update file path. */
export async function fileResponse(
  pathname: string,
  request: Request,
  manifest: string,
  fetcher: Fetcher,
  options: FileOptions = {},
): Promise<Response | null> {
  const m = FILE_PATH.exec(pathname);
  if (!m) return null;
  const [, version, ext] = m;
  if (version !== manifestVersion(manifest)) return new Response(null, { status: 404 });

  const range = request.headers.get("Range");
  const url = `${options.releases ?? RELEASES}/v${version}/3ds-recorder.${ext}`;
  const init: RequestInit = { headers: range ? { Range: range } : {}, redirect: "follow" };
  let upstream = await fetchStatus(fetcher, url, init);
  if (typeof upstream === "number") {
    const status1 = upstream;
    await new Promise((resolve) => setTimeout(resolve, options.retryDelayMs ?? RETRY_DELAY_MS));
    upstream = await fetchStatus(fetcher, url, init);
    const status2 = typeof upstream === "number" ? upstream : upstream.status;
    options.record?.({ version, ext, range: range !== null, status1, status2 });
    if (typeof upstream === "number") return new Response(null, { status: 502 });
  }
  if (upstream.status === 416) return new Response(null, { status: 416 });
  const headers = new Headers({ "Content-Type": "application/octet-stream" });
  for (const name of ["Content-Length", "Content-Range", "Accept-Ranges"]) {
    const value = upstream.headers.get(name);
    if (value) headers.set(name, value);
  }
  return new Response(upstream.body, { status: upstream.status, headers });
}
