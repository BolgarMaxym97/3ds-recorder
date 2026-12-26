// Tells Bing (and through it Copilot and other search engines) that the pages changed: IndexNow.
// Run it after a deploy that changed the words: node indexnow.mjs
export const INDEXNOW_KEY = "af5d2915bcf5c08877da95c00c894b5c"; // not a secret: build.mjs publishes it as /<key>.txt

if (import.meta.main) {
  const SITE = "https://recorder.uagamehub.com";
  const sitemap = await (await fetch(`${SITE}/sitemap.xml`)).text();
  const urlList = [...sitemap.matchAll(/<loc>(.*?)<\/loc>/g)].map((m) => m[1]);
  const response = await fetch("https://api.indexnow.org/indexnow", {
    method: "POST",
    headers: { "Content-Type": "application/json; charset=utf-8" },
    body: JSON.stringify({ host: new URL(SITE).host, key: INDEXNOW_KEY, keyLocation: `${SITE}/${INDEXNOW_KEY}.txt`, urlList }),
  });
  console.log(`${urlList.length} pages, IndexNow says ${response.status}`);
  if (!response.ok) process.exitCode = 1;
}
