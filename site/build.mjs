// Writes dist/: the front page (text.mjs), the article (article.mjs) and the guide (guide.mjs, from docs/) in each
// language, the pictures and videos, robots.txt and sitemap.xml.
import { execFileSync } from "node:child_process";
import { cpSync, mkdirSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { article, PUBLISHED } from "./article.mjs";
import { guide } from "./guide.mjs";
import { INDEXNOW_KEY } from "./indexnow.mjs";
import { en, uk } from "./text.mjs";

process.chdir(import.meta.dirname);

const SITE = "https://recorder.uagamehub.com";
const REPO = "https://github.com/BolgarMaxym97/3ds-recorder";
const CIA = `${REPO}/releases/latest/download/3ds-recorder.cia`;
const HOMEBREW = `${REPO}/releases/latest/download/3ds-recorder.3dsx`;
const DEMOS = `${REPO}/releases/download/v1.0.0`;
const PAGES = [en, uk];
const ARTICLE = "record-3ds-gameplay/";
const GUIDE = "guide/";

const attr = (s) => s.replaceAll("&", "&amp;").replaceAll('"', "&quot;");
const plain = (s) => s.replace(/<[^>]+>/g, "");

const LOGO = `<svg viewBox="0 0 48 48" width="34" height="34" aria-hidden="true"><rect x="1" y="1" width="46" height="46" rx="11" fill="#1f232a"/><rect x="9" y="6" width="30" height="18" rx="3" fill="#2f3640" stroke="#e8eaed" stroke-width="2"/><rect x="11" y="26" width="26" height="16" rx="3" fill="#2f3640" stroke="#9aa3ad" stroke-width="2"/><circle cx="24" cy="15" r="5" fill="#ff4d4f"/><rect x="18.5" y="31" width="11" height="6" rx="1.5" fill="#9aa3ad" opacity=".55"/></svg>`;

const round = (x, y, letter) => `<circle cx="${x}" cy="${y + 3}" r="21" fill="#0c0d10"/><circle cx="${x}" cy="${y}" r="21" fill="url(#key)"/><text x="${x}" y="${y + 7}">${letter}</text>`;
// An open Old 3DS, light from the top left. The clip lies over it, cut to the two screens (.console video).
const CONSOLE = `<svg viewBox="0 0 700 790" aria-hidden="true">
<defs>
<linearGradient id="lid" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#3a3f48"/><stop offset="1" stop-color="#1b1e23"/></linearGradient>
<linearGradient id="base" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#343942"/><stop offset="1" stop-color="#1d2026"/></linearGradient>
<linearGradient id="glass" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#17191d"/><stop offset="1" stop-color="#08090a"/></linearGradient>
<linearGradient id="key" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#4a505b"/><stop offset="1" stop-color="#292d34"/></linearGradient>
<radialGradient id="pad" cx=".38" cy=".32" r=".8"><stop offset="0" stop-color="#d5d8dd"/><stop offset="1" stop-color="#858b95"/></radialGradient>
</defs>
<rect x="8" y="4" width="684" height="384" rx="34" fill="url(#lid)"/><rect x="9.500" y="5.500" width="681" height="381" rx="32.500" fill="none" stroke="#fff" stroke-opacity=".16" stroke-width="2"/>
<rect x="26" y="22" width="648" height="338" rx="20" fill="url(#glass)"/><path d="M46 22H300L150 360H46a20 20 0 0 1-20-20V42a20 20 0 0 1 20-20Z" fill="#fff" opacity=".035"/>
<circle cx="350" cy="48" r="6" fill="#23262c"/><circle cx="350" cy="48" r="2.500" fill="#4a5160"/>
<g fill="#000">${[0, 1, 2].flatMap((r) => [0, 1, 2].map((c) => `<circle cx="${74 + c * 14}" cy="${182 + r * 14}" r="3"/><circle cx="${598 + c * 14}" cy="${182 + r * 14}" r="3"/>`)).join("")}</g>
<rect x="8" y="400" width="684" height="386" rx="34" fill="#0f1114"/><rect x="8" y="396" width="684" height="382" rx="34" fill="url(#base)"/><rect x="9.500" y="397.500" width="681" height="379" rx="32.500" fill="none" stroke="#fff" stroke-opacity=".13" stroke-width="2"/>
<rect x="60" y="374" width="580" height="40" rx="10" fill="#23262c"/><rect x="60" y="374" width="580" height="8" rx="4" fill="#fff" opacity=".1"/><path d="M178 374v40M522 374v40" stroke="#0f1114" stroke-width="3"/>
<rect x="180" y="426" width="340" height="260" rx="8" fill="#0a0b0d"/>
<circle cx="96" cy="504" r="50" fill="#14161a"/><circle cx="96" cy="507" r="39" fill="#0a0b0d"/><circle cx="96" cy="502" r="39" fill="url(#pad)"/><circle cx="96" cy="502" r="27" fill="#a6abb3" opacity=".6"/>
<path d="M82 596h28v24h24v28h-24v24H82v-24H58v-28h24z" fill="#0c0d10" transform="translate(0 4)"/><path d="M82 596h28v24h24v28h-24v24H82v-24H58v-28h24z" fill="url(#key)"/>
<g font-family="Inter,sans-serif" font-size="19" font-weight="700" fill="#dfe2e6" text-anchor="middle">${round(604, 478, "X")}${round(562, 520, "Y")}${round(646, 520, "A")}${round(604, 562, "B")}</g>
<g font-family="Inter,sans-serif" font-size="13" font-weight="700" fill="#b9bec6" text-anchor="middle"><g fill="#14161a"><rect x="196" y="704" width="96" height="32" rx="8"/><rect x="302" y="704" width="96" height="32" rx="8"/><rect x="408" y="704" width="96" height="32" rx="8"/></g><text x="244" y="725">SELECT</text><text x="350" y="725">HOME</text><text x="456" y="725">START</text></g>
<circle cx="604" cy="690" r="17" fill="#14161a"/><circle cx="604" cy="690" r="12" fill="url(#key)"/>
<rect x="648" y="420" width="26" height="11" rx="5.500" fill="#3a1214"/><rect class="led" x="648" y="420" width="26" height="11" rx="5.500" fill="#ff3b3e"/>
</svg>`;

// The dark theme: what the system asks for, unless the button in the header says otherwise (data-theme).
const DARK = "color-scheme:dark;--page:#14161a;--text:#e8eaed;--soft:#b9bec6;--band:#2b1013;--onband:#f7eced;--deep:#0c0d10;--line:#343a44;--code:#262a32;--btn:#ff4d4f;--onbtn:#14161a;--btnh:#ff7375;--kbd:#e8eaed;--onkbd:#14161a;--kbdh:#7d838d;--shot:#b5383b";
const THEME_COLORS = { light: "#ff4d4f", dark: "#2b1013" };

const CSS = `
@font-face{font-family:Inter;src:url(/media/inter.woff2) format("woff2");font-weight:100 900;font-display:swap}
:root{color-scheme:light;--red:#ff4d4f;--ink:#14161a;--page:#fff;--text:#14161a;--soft:#4b515b;--band:#ff4d4f;--onband:#14161a;--deep:#14161a;--line:#d9dce1;--code:#f0f1f3;--btn:#14161a;--onbtn:#fff;--btnh:#2c313a;--kbd:#14161a;--onkbd:#fff;--kbdh:#6b0f11;--shot:#ff4d4f}
:root[data-theme=dark]{${DARK}}
@media(prefers-color-scheme:dark){:root:not([data-theme=light]){${DARK}}}
*{box-sizing:border-box;min-width:0}
html{scroll-behavior:smooth;scroll-padding-top:72px}
body{margin:0;background:var(--page);color:var(--text);font:17px/1.55 Inter,system-ui,-apple-system,"Segoe UI",Roboto,sans-serif;overflow-x:clip}
img,video,svg{max-width:100%;height:auto;display:block}
a{color:inherit;text-underline-offset:3px}
h1,h2,h3,p,ul,ol,dl,dd,figure{margin:0;padding:0}
h1,h2{line-height:1.05;letter-spacing:-.03em;font-weight:800;text-wrap:balance}
h1{font-size:clamp(38px,5.6vw,72px)}
h2{font-size:clamp(30px,4vw,50px)}
h3{font-size:clamp(22px,2.4vw,30px);line-height:1.15;letter-spacing:-.02em;font-weight:750}
:focus-visible{outline:3px solid currentColor;outline-offset:3px;border-radius:6px}
.band{padding:clamp(48px,7vw,104px) max(5vw,16px)}
.in{max-width:1200px;margin:0 auto}
.red{background:var(--band);color:var(--onband)}
.dark{background:var(--deep);color:#e8eaed}
header .in{display:flex;align-items:center;gap:0 24px;min-height:72px}
header.red{padding:0 max(5vw,16px);position:sticky;top:0;z-index:5}
header .btn{display:none;min-height:44px;padding:0 18px;border-radius:12px;font-size:16px}
header.past .btn{display:inline-flex}
header .btn:hover{text-decoration:none}
header a{display:inline-flex;align-items:center;min-height:44px;text-decoration:none;font-weight:600;white-space:nowrap}
header a:hover{text-decoration:underline}
.brand{gap:10px;font-weight:800;font-size:19px;margin-right:auto}
.hero{padding-top:clamp(12px,2vw,28px);padding-bottom:clamp(40px,5vw,72px)}
.hero .in{display:grid;grid-template-columns:minmax(0,1fr) minmax(0,1.08fr);gap:clamp(28px,5vw,72px);align-items:center}
.hero p{font-size:clamp(18px,1.7vw,22px);line-height:1.45;margin-top:22px;max-width:30em;text-wrap:pretty}
.hero .small{font-size:15px;margin-top:18px}
.go{display:flex;flex-wrap:wrap;gap:12px;margin-top:30px}
.btn{display:inline-flex;align-items:center;justify-content:center;min-height:54px;padding:0 26px;border-radius:14px;font-weight:700;text-decoration:none;background:var(--btn);color:var(--onbtn);border:2px solid var(--btn)}
.btn:hover{background:var(--btnh);border-color:var(--btnh)}
.btn.line{background:none;color:inherit;border-color:currentColor}
.btn.line:hover{background:var(--btn);color:var(--onbtn);border-color:var(--btn)}
#theme{display:none;place-items:center;width:44px;height:44px;margin:0 -10px 0 -12px;padding:0;border:0;background:none;color:inherit;cursor:pointer}
.js #theme{display:grid}
#theme .sun{display:none}
:root[data-theme=dark] #theme .sun{display:block}
:root[data-theme=dark] #theme .moon{display:none}
@media(prefers-color-scheme:dark){:root:not([data-theme=light]) #theme .sun{display:block}:root:not([data-theme=light]) #theme .moon{display:none}}
.console div{position:relative}
.console{max-width:600px;margin:0 auto;width:100%}
.console video{position:absolute;left:21.4286%;width:57.1429%;top:9.6203%;height:75.9494%;clip-path:polygon(0 0,100% 0,100% 40%,50% 40%,50% 60%,90% 60%,90% 100%,10% 100%,10% 60%,50% 60%,50% 40%,0 40%)}
.console figcaption{text-align:center;font-size:15px;margin-top:6px}
.led{animation:led 2s ease-in-out infinite}
@keyframes led{0%,100%{opacity:.15}50%{opacity:1}}
.promo h2{max-width:16em}
.promo p{color:#b9bec6;margin-top:16px;max-width:44em}
.player{position:relative;margin-top:clamp(24px,3vw,40px)}
.player video{width:100%;aspect-ratio:16/9;border-radius:18px;background:#000}
#play{position:absolute;inset:0;margin:auto;width:clamp(76px,9vw,112px);height:clamp(76px,9vw,112px);border:0;border-radius:50%;background:var(--red);color:var(--ink);display:grid;place-items:center;cursor:pointer;transition:transform .15s}
#play[hidden]{display:none}
.player:hover #play{transform:scale(1.07)}
#pause{font:inherit;font-weight:700;color:inherit;background:none;border:0;min-height:44px;padding:0 8px;text-decoration:underline;text-underline-offset:3px;cursor:pointer}
.promo a{color:#fff}
.promo .fine{font-size:14px;color:#9aa3ad}
.keys{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:24px clamp(24px,4vw,56px);margin-top:clamp(28px,4vw,48px)}
.keys p{font-size:19px;font-weight:600;margin-top:16px;line-height:1.35}
.combo{display:flex;align-items:center;gap:10px;font-weight:800;font-size:22px}
kbd{display:inline-grid;place-items:center;font:800 24px/1 Inter,sans-serif;height:64px;min-width:64px;padding:0 16px;border-radius:32px;background:var(--kbd);color:var(--onkbd);box-shadow:0 5px 0 var(--kbdh)}
kbd.r{min-width:92px;border-radius:14px 34px 14px 14px}
kbd.wide{font-size:17px;border-radius:14px}
.note{margin-top:28px;font-size:16px}
.rows{display:grid;gap:clamp(56px,8vw,112px)}
.row{display:grid;grid-template-columns:minmax(0,1fr) minmax(0,1fr);gap:clamp(24px,6vw,96px);align-items:center}
.row:nth-child(even) .shot{order:2}
.row p{margin-top:16px;color:var(--soft);font-size:18px;max-width:32em;text-wrap:pretty}
.shot{background:var(--shot);border-radius:28px;padding:clamp(20px,4vw,48px)}
.shot img{width:100%;max-width:400px;margin:0 auto}
.shot img,.pics img{clip-path:polygon(0 0,100% 0,100% 50%,90% 50%,90% 100%,10% 100%,10% 50%,0 50%)}
.tape{background:var(--ink);color:#fff;border-radius:18px;padding:clamp(18px,2.6vw,32px);font-weight:700}
.tape .press{display:flex;flex-direction:column;align-items:flex-end;gap:10px}
.tape .combo{font-size:18px}
.tape kbd{background:#fff;color:var(--ink);height:44px;min-width:44px;font-size:18px;box-shadow:none}
.tape kbd.wide{font-size:14px;padding:0 12px}
.film{position:relative;margin:18px 0 12px}
.film::before{content:"";position:absolute;left:0;top:0;bottom:0;width:40%;background:var(--ink);opacity:.72}
.film::after{content:"";position:absolute;left:40%;right:0;top:-5px;bottom:-5px;border:5px solid var(--red);border-radius:10px}
.film img{width:100%;max-width:none;clip-path:none}
.tape .clip{margin:0 0 0 40%;color:#fff;font-size:clamp(15px,1.5vw,18px);line-height:1.35}
.more{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:36px clamp(24px,4vw,56px);margin-top:clamp(28px,4vw,48px)}
.more h3{font-size:20px}
.more p{color:#b9bec6;margin-top:8px}
.more a{color:#fff}
.fps{display:grid;gap:22px;margin-top:clamp(28px,4vw,44px)}
.fps dt{font-weight:600;font-size:18px;margin-bottom:8px}
.fps dd{display:flex;align-items:center;background:var(--red);color:var(--ink);height:72px;padding:0 20px;border-radius:14px;font-weight:800;font-size:clamp(22px,3vw,32px);letter-spacing:-.02em;white-space:nowrap}
.facts{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:28px clamp(24px,4vw,56px);margin-top:clamp(32px,5vw,56px)}
.facts b{display:block;font-size:clamp(30px,3.4vw,44px);line-height:1.1;letter-spacing:-.03em;font-weight:800}
.facts p{color:var(--soft);margin-top:6px}
.compare{display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:20px 32px;margin-top:clamp(36px,5vw,64px);padding-top:clamp(24px,3vw,36px);border-top:2px solid var(--text)}
.compare p{font-size:clamp(20px,2vw,24px);font-weight:700;line-height:1.3;max-width:26em}
.setup{display:grid;grid-template-columns:minmax(0,1.6fr) minmax(0,1fr);gap:clamp(32px,6vw,88px);align-items:start;margin-top:clamp(28px,4vw,48px)}
.setup ol{list-style:none;counter-reset:s;display:grid;gap:24px}
.setup li{counter-increment:s;position:relative;padding-left:60px;font-size:18px;min-height:42px;padding-top:6px}
.setup li::before{content:counter(s);position:absolute;left:0;top:0;width:42px;height:42px;border-radius:50%;background:var(--red);color:var(--ink);display:grid;place-items:center;font-weight:800}
.setup a{color:#fff}
.after{margin-top:28px;padding-left:60px;color:#b9bec6}
.qr{background:#fff;color:var(--ink);border-radius:24px;padding:28px;text-align:center}
.qr img{width:100%;max-width:240px;margin:0 auto;image-rendering:pixelated}
.qr p{margin-top:12px;font-weight:600}
.files{margin-top:20px;color:#b9bec6;text-align:center}
.files a{display:inline-flex;align-items:center;min-height:44px;margin:0 8px;font-weight:700}
.faq{display:grid;grid-template-columns:minmax(0,1fr) minmax(0,2fr);gap:24px clamp(32px,6vw,88px)}
details{border-top:2px solid var(--text)}
details:last-of-type{border-bottom:2px solid var(--text)}
summary{display:flex;justify-content:space-between;gap:16px;padding:18px 0;font-weight:700;font-size:19px;line-height:1.35;cursor:pointer;list-style:none}
summary::-webkit-details-marker{display:none}
summary::after{content:"+";font-size:28px;line-height:1;font-weight:500}
details[open] summary::after{content:"–"}
details p{padding:0 40px 20px 0;color:var(--soft);overflow-wrap:anywhere}
.doc{display:grid;grid-template-columns:minmax(0,1fr) minmax(0,3fr);gap:32px clamp(32px,6vw,88px);align-items:start}
.top h1{font-size:clamp(34px,5vw,60px);max-width:16em}
.top p{font-size:clamp(18px,1.7vw,22px);line-height:1.45;margin-top:18px;max-width:36em;text-wrap:pretty}
.top .band{padding-top:0}
.toc{position:sticky;top:96px;font-size:15px}
.toc a{display:block;padding:7px 0;line-height:1.35;text-decoration:none;font-weight:600}
.toc a:hover{text-decoration:underline}
.text{max-width:46em;overflow-wrap:break-word}
.text h2{font-size:clamp(26px,3vw,36px);margin:56px 0 16px;scroll-margin-top:96px}
.text>h2:first-child,.text>.by+h2{margin-top:0}
.text h3{margin:32px 0 10px}
.text p{margin:14px 0}
.text ul,.text ol{padding-left:22px;margin:14px 0}
.text li{margin:9px 0}
.text code{font:.88em ui-monospace,Menlo,Consolas,monospace;background:var(--code);border-radius:5px;padding:2px 5px}
.text .by{color:var(--soft);font-size:15px;margin:0 0 40px}
.text .go .btn{margin:0}
.wide{overflow-x:auto;margin:28px 0}
table{border-collapse:collapse;width:100%;min-width:640px;font-size:15px;line-height:1.35}
th,td{text-align:left;vertical-align:top;padding:11px 14px 11px 0;border-bottom:1px solid var(--line)}
thead th{border-bottom:2px solid var(--text)}
.text .pics{display:flex;flex-wrap:wrap;justify-content:center;gap:clamp(20px,3vw,32px);width:fit-content;max-width:100%;margin:28px 0;padding:clamp(20px,3vw,32px);border-radius:24px;background:var(--shot)}
.pics img{width:min(280px,100%)}
footer ul{list-style:none;display:flex;flex-wrap:wrap;gap:4px 28px;margin-top:36px}
footer li a{display:inline-flex;align-items:center;min-height:44px;font-weight:600}
footer .small{font-size:14px;margin-top:20px}
@media(max-width:820px){.hero .in,.row,.setup,.faq,.doc{grid-template-columns:minmax(0,1fr)}.toc{position:static;columns:2;column-gap:28px}.toc a{break-inside:avoid}.row .shot{order:2}.more{grid-template-columns:repeat(2,minmax(0,1fr))}.console{max-width:480px}}
@media(max-width:1020px){header .nav{display:none}}
@media(max-width:600px){header .in{min-height:60px;gap:0 14px}header.past .brand{font-size:0;gap:0}header.past a[lang]{display:none}.keys,.more,.facts{grid-template-columns:minmax(0,1fr)}.go .btn{flex:1 1 100%}.toc{columns:1}.after{padding-left:0}}
@media(max-width:360px){header .in{gap:0 10px}.brand{font-size:17px;gap:8px}}
@media(prefers-reduced-motion:reduce){.led{animation:none}html{scroll-behavior:auto}}
`;

const tape = (t, alt) => `<div class="tape" role="img" aria-label="${attr(alt)}"><div class="press">${t.tape.press}<div class="combo"><kbd>X</kbd>+<kbd class="wide">SELECT</kbd></div></div><div class="film"><img src="/media/tape.jpg" width="1200" height="240" loading="lazy" alt=""></div><p class="clip">${t.tape.clip}</p></div>`;

function schema(t) {
  const url = SITE + t.path;
  return JSON.stringify({
    "@context": "https://schema.org",
    "@graph": [
      // The site's name in search results: read from the root page only
      ...(t.path === "/" ? [{ "@type": "WebSite", "@id": `${SITE}/#site`, name: "3DS Recorder", url: `${SITE}/`, inLanguage: ["en", "uk"] }] : []),
      { "@type": "SoftwareApplication", "@id": `${SITE}/#app`, name: "3DS Recorder", url, description: t.description, applicationCategory: "MultimediaApplication", operatingSystem: "Nintendo 3DS, Luma3DS 13.2+", inLanguage: t.lang, isAccessibleForFree: true, offers: { "@type": "Offer", price: "0", priceCurrency: "USD" }, downloadUrl: CIA, license: `${REPO}/blob/main/LICENSE`, sameAs: [REPO], image: `${SITE}/media/og-${t.lang}.jpg`, screenshot: t.rows.map(([shot]) => `${SITE}/shots/${t.shots}/${shot}.png`), author: { "@type": "Person", name: "Max Bolhar" } },
      { "@type": "VideoObject", name: "3DS Recorder 2.0", description: t.promoText, thumbnailUrl: `${SITE}/media/promo.jpg`, contentUrl: `${SITE}/media/promo.mp4`, inLanguage: "en", uploadDate: "2026-12-07T00:00:00+02:00", duration: "PT49S" },
      { "@type": "FAQPage", inLanguage: t.lang, mainEntity: t.faq.map(([q, a]) => ({ "@type": "Question", name: q, acceptedAnswer: { "@type": "Answer", text: plain(a) } })) },
    ],
  }).replaceAll("<", "\\u003c");
}

// Before the first paint: the theme chosen here earlier. Without one the CSS follows the system.
const THEME_HEAD = `<script>{const d=document.documentElement;d.classList.add("js");try{const t=localStorage.getItem("theme");if(t==="light"||t==="dark")d.dataset.theme=t}catch{}}</script>`;
const themeButton = (t) => `<button id="theme" type="button" aria-label="${t.theme}" title="${t.theme}"><svg class="moon" viewBox="0 0 24 24" width="22" height="22" aria-hidden="true"><path d="M20 14.500A8.500 8.500 0 0 1 9.500 4a8.500 8.500 0 1 0 10.500 10.500Z" fill="none" stroke="currentColor" stroke-width="2" stroke-linejoin="round"/></svg><svg class="sun" viewBox="0 0 24 24" width="22" height="22" aria-hidden="true"><circle cx="12" cy="12" r="4" fill="none" stroke="currentColor" stroke-width="2"/><path d="M12 2v2.500M12 19.500V22M2 12h2.500M19.500 12H22M4.900 4.900l1.800 1.800M17.300 17.300l1.800 1.800M4.900 19.100l1.800-1.800M17.300 6.700l1.800-1.800" stroke="currentColor" stroke-width="2" stroke-linecap="round"/></svg></button>`;
// Choosing the system's own theme forgets the choice, so the page follows the system again.
const THEME_SCRIPT = `<script>
{
  const root = document.documentElement;
  const system = matchMedia("(prefers-color-scheme: dark)");
  const dark = () => (root.dataset.theme ? root.dataset.theme === "dark" : system.matches);
  const paint = () => document.querySelectorAll('meta[name="theme-color"]').forEach((m) => { m.content = dark() ? "${THEME_COLORS.dark}" : "${THEME_COLORS.light}"; });
  document.getElementById("theme").addEventListener("click", () => {
    const next = !dark();
    if (next === system.matches) delete root.dataset.theme;
    else root.dataset.theme = next ? "dark" : "light";
    try {
      if (root.dataset.theme) localStorage.setItem("theme", root.dataset.theme);
      else localStorage.removeItem("theme");
    } catch {}
    paint();
  });
  system.addEventListener("change", paint);
  paint();
}
</script>
`;

// path: under the language's own address, "" for the front page
function head(t, path, title, description, type, graph) {
  const other = PAGES.find((p) => p !== t);
  return `<!doctype html>
<html lang="${t.lang}">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>${title}</title>
<meta name="description" content="${attr(description)}">
<meta name="robots" content="max-image-preview:large">
<link rel="canonical" href="${SITE}${t.path}${path}">
${PAGES.map((p) => `<link rel="alternate" hreflang="${p.lang}" href="${SITE}${p.path}${path}">`).join("\n")}
<link rel="alternate" hreflang="x-default" href="${SITE}/${path}">
<link rel="icon" href="/favicon.ico" sizes="48x48">
<link rel="icon" href="/favicon.svg" type="image/svg+xml">
<link rel="icon" href="/favicon.png" type="image/png" sizes="96x96">
<link rel="apple-touch-icon" href="/apple-touch-icon.png">
${path ? "" : `<link rel="preload" href="/media/hero.jpg" as="image" fetchpriority="high">\n`}<link rel="preload" href="/media/inter.woff2" as="font" type="font/woff2" crossorigin>
<meta name="theme-color" content="${THEME_COLORS.light}" media="(prefers-color-scheme: light)">
<meta name="theme-color" content="${THEME_COLORS.dark}" media="(prefers-color-scheme: dark)">
<meta property="og:site_name" content="3DS Recorder">
<meta property="og:type" content="${type}">
<meta property="og:locale" content="${t.locale}">
<meta property="og:locale:alternate" content="${other.locale}">
<meta property="og:title" content="${attr(title)}">
<meta property="og:description" content="${attr(description)}">
<meta property="og:url" content="${SITE}${t.path}${path}">
<meta property="og:image" content="${SITE}/media/og-${t.lang}.jpg">
<meta property="og:image:width" content="1200">
<meta property="og:image:height" content="630">
<meta property="og:image:alt" content="${attr(t.clipLabel)}">
<meta name="twitter:card" content="summary_large_image">
<script type="application/ld+json">${graph}</script>
<style>${CSS}</style>
${THEME_HEAD}
</head>
<body>
`;
}

const footer = (t, title) => `<footer class="band red"><div class="in">
<h2>${title}</h2>
<div class="go"><a class="btn" href="${CIA}">${t.download}</a><a class="btn line" href="${t.readme}">${t.source}</a></div>
<ul><li><a href="${t.path}${ARTICLE}">${article[t.lang].link}</a></li><li><a href="${t.path}${GUIDE}">${t.guideLink}</a></li><li><a href="${REPO}/releases">${t.releases}</a></li><li><a href="${REPO}/issues">${t.report}</a></li><li><a href="https://ko-fi.com/maksymbolhar">${t.support} (Ko-fi)</a></li><li><a href="https://send.monobank.ua/jar/9jJDGho7H8">${t.jar}</a></li><li><a href="https://uagamehub.com/">${t.hub}</a></li></ul>
<p class="small">${t.made}. ${t.legal}</p>
</div></footer>
`;

// The article and the guide: a title, the contents at the side, the text.
function textPage(t, path, d) {
  const other = PAGES.find((p) => p !== t);
  const url = `${SITE}${t.path}${path}`;
  const graph = JSON.stringify({
    "@context": "https://schema.org",
    "@graph": [
      { "@type": d.type, headline: d.title, description: d.description, url, mainEntityOfPage: url, inLanguage: t.lang, image: `${SITE}/media/og-${t.lang}.jpg`, author: { "@type": "Person", name: "Max Bolhar", url: "https://github.com/BolgarMaxym97" }, about: { "@id": `${SITE}/#app` }, ...(d.published ? { datePublished: d.published } : {}) },
      { "@type": "BreadcrumbList", itemListElement: [
        { "@type": "ListItem", position: 1, name: "3DS Recorder", item: SITE + t.path },
        { "@type": "ListItem", position: 2, name: d.crumb, item: url },
      ] },
    ],
  }).replaceAll("<", "\\u003c");
  return `${head(t, path, d.tab, d.description, "article", graph)}<header class="red"><div class="in">
<a class="brand" href="${t.path}">${LOGO}3DS Recorder</a>
<a class="nav" href="${t.path}#install">${t.nav.install}</a>${path === GUIDE ? `<a class="nav" href="${t.path}${ARTICLE}">${article[t.lang].link}</a>` : `<a class="nav" href="${t.path}${GUIDE}">${t.guideLink}</a>`}
<a href="${other.path}${path}" lang="${other.lang}" hreflang="${other.lang}">${t.other}</a>
${themeButton(t)}
</div></header>
<main>
<section class="band red top"><div class="in"><h1>${d.title}</h1><p>${d.lead}</p></div></section>
<section class="band"><div class="in doc">
<nav class="toc" aria-label="${t.contents}">${d.sections.map(([id, name]) => `<a href="#${id}">${name}</a>`).join("")}</nav>
<div class="text">${d.body}</div>
</div></section>
</main>
${footer(t, t.endTitle)}${THEME_SCRIPT}</body>
</html>
`;
}

function articlePage(t) {
  const a = article[t.lang];
  const sections = [...a.body.matchAll(/<h2 id="(\w+)">(.*?)<\/h2>/g)].map((m) => [m[1], m[2]]);
  return textPage(t, ARTICLE, { type: "Article", title: a.title, tab: a.title, crumb: a.link, description: a.description, lead: a.lead, sections, published: PUBLISHED, body: `${a.body}<div class="go"><a class="btn" href="${t.path}#install">${a.cta}</a></div>` });
}

function guidePage(t, g) {
  return textPage(t, GUIDE, { type: "TechArticle", title: t.guideTitle, tab: t.guideTab, crumb: t.guideLink, description: t.guideDescription, lead: t.guideLead, sections: g.sections, body: g.body });
}

function page(t) {
  const other = PAGES.find((p) => p !== t);
  return `${head(t, "", t.title, t.description, "website", schema(t))}<header class="red"><div class="in">
<a class="brand" href="${t.path}">${LOGO}3DS Recorder</a>
<a class="nav" href="#features">${t.nav.features}</a><a class="nav" href="#install">${t.nav.install}</a><a class="nav" href="#faq">${t.nav.faq}</a><a class="nav" href="${t.path}${GUIDE}">${t.nav.guide}</a>
<a href="${other.path}" lang="${other.lang}" hreflang="${other.lang}">${t.other}</a>
${themeButton(t)}
<a class="btn" href="${CIA}">${t.download}</a>
</div></header>
<main>
<section class="band red hero"><div class="in">
<div>
<h1>${t.h1}</h1>
<p>${t.lead}</p>
<div class="go"><a class="btn" href="${CIA}">${t.download}</a><a class="btn line" href="#install">${t.how}</a></div>
<p class="small">${t.free}</p>
</div>
<figure class="console"><div>${CONSOLE}<video id="clip" src="/media/hero.mp4" poster="/media/hero.jpg" width="800" height="1200" muted loop autoplay playsinline aria-label="${attr(t.clipLabel)}"></video></div><figcaption>${t.clipNote} <button id="pause" type="button" data-play="${t.play}" data-pause="${t.pause}">${t.pause}</button></figcaption></figure>
</div></section>

<section class="band dark promo" id="video"><div class="in">
<h2>${t.promoTitle}</h2>
<p>${t.promoText}</p>
<div class="player"><video id="promo" controls playsinline preload="none" poster="/media/promo.jpg" width="1280" height="720" src="/media/promo.mp4"></video><button id="play" type="button" hidden aria-label="${attr(t.playPromo)}"><svg viewBox="0 0 24 24" width="44" height="44" aria-hidden="true"><path d="M7 4.500v15a1 1 0 0 0 1.500.86l12.500-7.500a1 1 0 0 0 0-1.720L8.500 3.640A1 1 0 0 0 7 4.500Z" fill="currentColor"/></svg></button></div>
<p>${t.demos} <a href="${DEMOS}/demo-old3ds-mk7.mp4">${t.demo1}</a>, <a href="${DEMOS}/demo-new3ds-re-revelations.mp4">${t.demo2}</a>.</p>
<p class="fine">${t.credits}</p>
</div></section>

<section class="band red"><div class="in">
<h2>${t.keysTitle}</h2>
<div class="keys">${t.keys.map(([key, text]) => `<div><div class="combo"><kbd${key === "R" ? ' class="r"' : ""}>${key}</kbd>+<kbd class="wide">SELECT</kbd></div><p>${text}</p></div>`).join("")}</div>
<p class="note">${t.keysNote}</p>
</div></section>

<section class="band" id="features"><div class="in rows">
${t.rows.map(([shot, title, text, alt]) => `<div class="row"><div class="shot">${shot === "replay" ? tape(t, alt) : `<img src="/shots/${t.shots}/${shot}.png" width="400" height="480" loading="lazy" alt="${attr(alt)}">`}</div><div><h2>${title}</h2><p>${text}</p></div></div>`).join("\n")}
</div></section>

<section class="band dark"><div class="in">
<h2>${t.moreTitle}</h2>
<div class="more">${t.more.map(([title, text]) => `<div><h3>${title}</h3><p>${text}</p></div>`).join("")}</div>
</div></section>

<section class="band"><div class="in">
<h2>${t.fpsTitle}</h2>
<dl class="fps">${t.fps.map(([name, fps]) => `<div><dt>${name}</dt><dd style="width:${(fps / 60) * 100}%">${t.upTo} ${fps} ${t.fpsUnit}</dd></div>`).join("")}</dl>
<div class="facts">${t.facts.map(([n, text]) => `<div><b>${n}</b><p>${text}</p></div>`).join("")}</div>
<div class="compare"><p>${t.compare}</p><a class="btn" href="${t.path}${ARTICLE}">${t.compareLink}</a></div>
</div></section>

<section class="band dark" id="install"><div class="in">
<h2>${t.installTitle}</h2>
<div class="setup">
<div><ol>${t.steps.map((s) => `<li>${s}</li>`).join("")}</ol><p class="after">${t.after}</p></div>
<div><div class="qr"><img src="/shots/qr.png" width="240" height="240" loading="lazy" alt="${attr(t.qrAlt)}"><p>${t.qrNote}</p></div>
<p class="files">${t.files}<br><a href="${CIA}">.cia</a><a href="${HOMEBREW}">.3dsx</a></p></div>
</div>
</div></section>

<section class="band" id="faq"><div class="in faq">
<h2>${t.faqTitle}</h2>
<div>${t.faq.map(([q, a], i) => `<details${i ? "" : " open"}><summary>${q}</summary><p>${a}${i === t.faq.length - 1 ? ` <a href="${t.privacy}">${t.privacyLink}</a>` : ""}</p></details>`).join("")}</div>
</div></section>
</main>
${footer(t, t.endTitle)}${THEME_SCRIPT}<script>
{
  const clip = document.getElementById("clip");
  const pause = document.getElementById("pause");
  const label = () => { pause.textContent = clip.paused ? pause.dataset.play : pause.dataset.pause; };
  clip.addEventListener("play", label);
  clip.addEventListener("pause", label);
  pause.addEventListener("click", () => (clip.paused ? clip.play() : clip.pause()));
  if (matchMedia("(prefers-reduced-motion: reduce)").matches) { clip.autoplay = false; clip.pause(); }
  label();

  const promo = document.getElementById("promo");
  const play = document.getElementById("play");
  promo.controls = false;
  play.hidden = false;
  promo.addEventListener("play", () => { promo.controls = true; play.hidden = true; }, { once: true });
  play.addEventListener("click", () => { promo.play(); promo.focus(); });

  const header = document.querySelector("header");
  new IntersectionObserver(([hero]) => header.classList.toggle("past", !hero.isIntersecting), { rootMargin: "-72px 0px 0px" })
    .observe(document.querySelector(".hero .go"));
}
</script>
</body>
</html>
`;
}

rmSync("dist", { recursive: true, force: true });
mkdirSync("dist/uk", { recursive: true });
cpSync("media", "dist/media", { recursive: true });
for (const t of PAGES) {
  mkdirSync(`dist/shots/${t.shots}`, { recursive: true });
  for (const [shot] of t.rows) cpSync(`../docs/screenshots/${t.shots}/${shot}.png`, `dist/shots/${t.shots}/${shot}.png`);
  writeFileSync(`dist${t.path}index.html`, page(t));

  const g = guide(t.guideFile);
  for (const shot of g.shots) cpSync(`../docs/screenshots/${shot}`, `dist/shots/${shot}`);
  mkdirSync(`dist${t.path}${GUIDE}`);
  writeFileSync(`dist${t.path}${GUIDE}index.html`, guidePage(t, g));
  mkdirSync(`dist${t.path}${ARTICLE}`);
  writeFileSync(`dist${t.path}${ARTICLE}index.html`, articlePage(t));
}
cpSync("../docs/qr-latest-cia.png", "dist/shots/qr.png");
writeFileSync("dist/404.html", `<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1"><meta name="robots" content="noindex"><title>${en.lost}</title><link rel="icon" href="/favicon.svg" type="image/svg+xml"><style>${CSS}body{background:var(--band);color:var(--onband)}</style>${THEME_HEAD}</head><body><main class="band"><div class="in"><h1>${en.lost}</h1><div class="go"><a class="btn" href="/">${en.home}</a><a class="btn line" href="/uk/" lang="uk">Українською</a></div></div></main></body></html>
`);
writeFileSync("dist/favicon.svg", LOGO.replace("<svg ", '<svg xmlns="http://www.w3.org/2000/svg" '));
for (const icon of ["favicon.ico", "favicon.png", "apple-touch-icon.png"]) renameSync(`dist/media/${icon}`, `dist/${icon}`);
writeFileSync("dist/_headers", "/media/*\n  Cache-Control: public, max-age=86400\n/shots/*\n  Cache-Control: public, max-age=86400\n");
writeFileSync("dist/robots.txt", `User-agent: *\nAllow: /\n\nSitemap: ${SITE}/sitemap.xml\n`);
// IndexNow's key, for anyone to read: it proves the site is ours (indexnow.mjs).
writeFileSync(`dist/${INDEXNOW_KEY}.txt`, INDEXNOW_KEY);
// The day a page's words last changed: the last commit, or today while they are not committed.
const git = (...args) => execFileSync("git", args, { encoding: "utf8" }).trim();
const changed = (...files) => (git("status", "--porcelain", "--", ...files) ? "" : git("log", "-1", "--format=%cs", "--", ...files)) || new Date().toISOString().slice(0, 10);
const WORDS = { "": ["text.mjs"], [ARTICLE]: ["article.mjs"], [GUIDE]: ["../docs/guide.md", "../docs/guide.uk.md"] };
const links = (path) => PAGES.map((p) => `<xhtml:link rel="alternate" hreflang="${p.lang}" href="${SITE}${p.path}${path}"/>`).join("") + `<xhtml:link rel="alternate" hreflang="x-default" href="${SITE}/${path}"/>`;
writeFileSync("dist/sitemap.xml", `<?xml version="1.0" encoding="UTF-8"?>
<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9" xmlns:xhtml="http://www.w3.org/1999/xhtml">
${["", ARTICLE, GUIDE].flatMap((path) => PAGES.map((p) => `  <url><loc>${SITE}${p.path}${path}</loc><lastmod>${changed(...WORDS[path])}</lastmod>${links(path)}</url>`)).join("\n")}
</urlset>
`);
