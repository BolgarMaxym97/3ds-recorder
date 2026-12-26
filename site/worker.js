// The pages are in dist/ (build.mjs). Plain http leads to https; videos answer Range requests,
// which static assets do not do by themselves and Safari needs to play a video.
export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    if (url.hostname === "recorder.uagamehub.com" && url.protocol === "http:") {
      url.protocol = "https:";
      return Response.redirect(url.href, 301);
    }
    const response = await env.ASSETS.fetch(request);
    if (!url.pathname.endsWith(".mp4") || response.status !== 200) return response;

    const headers = new Headers(response.headers);
    headers.set("Accept-Ranges", "bytes");
    const range = /^bytes=(\d*)-(\d*)$/.exec(request.headers.get("Range") ?? "");
    if (request.method !== "GET" || !range || (!range[1] && !range[2])) return new Response(response.body, { headers });

    const file = await response.arrayBuffer();
    const size = file.byteLength;
    const start = range[1] ? Number(range[1]) : Math.max(0, size - Number(range[2]));
    const end = range[1] && range[2] ? Math.min(Number(range[2]), size - 1) : size - 1;
    if (start > end) {
      return new Response(null, { status: 416, headers: { "Content-Range": `bytes */${size}` } });
    }
    headers.set("Content-Range", `bytes ${start}-${end}/${size}`);
    headers.set("Content-Length", String(end - start + 1));
    return new Response(file.slice(start, end + 1), { status: 206, headers });
  },
};
