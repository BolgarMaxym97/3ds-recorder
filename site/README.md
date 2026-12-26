# recorder.uagamehub.com

The page that presents 3DS Recorder: English at `/`, Ukrainian at `/uk/`. A Cloudflare Worker with static files.

- `text.mjs` — the words in both languages; `build.mjs` — the page itself. It writes `dist/` (not in git) and takes the
  screenshots and the QR code from `docs/`.
- `article.mjs` — "How to record 3DS gameplay" (`/record-3ds-gameplay/`). `guide.mjs` — `/guide/`, made from
  `docs/guide.md` and `docs/guide.uk.md`: edit them there. It stops the build on Markdown it does not know.
- `media/` — the promo (`tools/promo`), the clip on the console, the pictures for links (`og-*.jpg`), the font (Inter, a
  subset of `app/assets/fonts`).
- `worker.js` — http to https, and Range requests for the videos.

Look at it and publish it (wrangler comes from `stats/`; it runs `build.mjs` itself):

```sh
cd site
../stats/node_modules/.bin/wrangler dev --host localhost
../stats/node_modules/.bin/wrangler deploy
node indexnow.mjs # when the words changed: tells Bing
```
