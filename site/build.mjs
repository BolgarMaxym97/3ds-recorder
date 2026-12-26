// Writes dist/: the page in each language (text.mjs), the pictures and videos, robots.txt and sitemap.xml.
import { cpSync, mkdirSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { en, uk } from "./text.mjs";

process.chdir(import.meta.dirname);

const SITE = "https://recorder.uagamehub.com";
const REPO = "https://github.com/BolgarMaxym97/3ds-recorder";
const CIA = `${REPO}/releases/latest/download/3ds-recorder.cia`;
const HOMEBREW = `${REPO}/releases/latest/download/3ds-recorder.3dsx`;
const DEMOS = `${REPO}/releases/download/v1.0.0`;
const PAGES = [en, uk];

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

const CSS = `
@font-face{font-family:Inter;src:url(/media/inter.woff2) format("woff2");font-weight:100 900;font-display:swap}
:root{color-scheme:light;--red:#ff4d4f;--ink:#14161a;--coal:#1f232a;--soft:#4b515b}
*{box-sizing:border-box;min-width:0}
html{scroll-behavior:smooth;scroll-padding-top:72px}
body{margin:0;background:#fff;color:var(--ink);font:17px/1.55 Inter,system-ui,-apple-system,"Segoe UI",Roboto,sans-serif;overflow-x:clip}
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
.red{background:var(--red)}
.dark{background:var(--ink);color:#e8eaed}
header .in{display:flex;align-items:center;gap:0 24px;min-height:72px}
header.red{padding:0 max(5vw,16px);position:sticky;top:0;z-index:5}
header .btn{display:none;min-height:44px;padding:0 18px;border-radius:12px;font-size:16px}
header.past .btn{display:inline-flex}
header .btn:hover{text-decoration:none}
header a{display:inline-flex;align-items:center;min-height:44px;text-decoration:none;font-weight:600}
header a:hover{text-decoration:underline}
.brand{gap:10px;font-weight:800;font-size:19px;margin-right:auto}
.hero{padding-top:clamp(12px,2vw,28px);padding-bottom:clamp(40px,5vw,72px)}
.hero .in{display:grid;grid-template-columns:minmax(0,1fr) minmax(0,1.08fr);gap:clamp(28px,5vw,72px);align-items:center}
.hero p{font-size:clamp(18px,1.7vw,22px);line-height:1.45;margin-top:22px;max-width:30em;text-wrap:pretty}
.hero .small{font-size:15px;margin-top:18px}
.go{display:flex;flex-wrap:wrap;gap:12px;margin-top:30px}
.btn{display:inline-flex;align-items:center;justify-content:center;min-height:54px;padding:0 26px;border-radius:14px;font-weight:700;text-decoration:none;background:var(--ink);color:#fff;border:2px solid var(--ink)}
.btn:hover{background:#2c313a;border-color:#2c313a}
.btn.line{background:none;color:var(--ink)}
.btn.line:hover{background:var(--ink);color:#fff;border-color:var(--ink)}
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
kbd{display:inline-grid;place-items:center;font:800 24px/1 Inter,sans-serif;height:64px;min-width:64px;padding:0 16px;border-radius:32px;background:var(--ink);color:#fff;box-shadow:0 5px 0 #6b0f11}
kbd.r{min-width:92px;border-radius:14px 34px 14px 14px}
kbd.wide{font-size:17px;border-radius:14px}
.note{margin-top:28px;font-size:16px}
.rows{display:grid;gap:clamp(56px,8vw,112px)}
.row{display:grid;grid-template-columns:minmax(0,1fr) minmax(0,1fr);gap:clamp(24px,6vw,96px);align-items:center}
.row:nth-child(even) .shot{order:2}
.row p{margin-top:16px;color:var(--soft);font-size:18px;max-width:32em;text-wrap:pretty}
.shot{background:var(--red);border-radius:28px;padding:clamp(20px,4vw,48px)}
.shot img{width:100%;max-width:400px;margin:0 auto;clip-path:polygon(0 0,100% 0,100% 50%,90% 50%,90% 100%,10% 100%,10% 50%,0 50%)}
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
.fps dd{display:flex;align-items:center;background:var(--red);height:72px;padding:0 20px;border-radius:14px;font-weight:800;font-size:clamp(22px,3vw,32px);letter-spacing:-.02em;white-space:nowrap}
.facts{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:28px clamp(24px,4vw,56px);margin-top:clamp(32px,5vw,56px)}
.facts b{display:block;font-size:clamp(30px,3.4vw,44px);line-height:1.1;letter-spacing:-.03em;font-weight:800}
.facts p{color:var(--soft);margin-top:6px}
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
details{border-top:2px solid var(--ink)}
details:last-of-type{border-bottom:2px solid var(--ink)}
summary{display:flex;justify-content:space-between;gap:16px;padding:18px 0;font-weight:700;font-size:19px;line-height:1.35;cursor:pointer;list-style:none}
summary::-webkit-details-marker{display:none}
summary::after{content:"+";font-size:28px;line-height:1;font-weight:500}
details[open] summary::after{content:"–"}
details p{padding:0 40px 20px 0;color:var(--soft);overflow-wrap:anywhere}
footer ul{list-style:none;display:flex;flex-wrap:wrap;gap:4px 28px;margin-top:36px}
footer li a{display:inline-flex;align-items:center;min-height:44px;font-weight:600}
footer .small{font-size:14px;margin-top:20px}
@media(max-width:820px){.hero .in,.row,.setup,.faq{grid-template-columns:minmax(0,1fr)}.row .shot{order:2}.more{grid-template-columns:repeat(2,minmax(0,1fr))}.console{max-width:480px}}
@media(max-width:760px){header .nav{display:none}}
@media(max-width:600px){header .in{min-height:60px;gap:0 14px}header.past .brand{font-size:0;gap:0}.keys,.more,.facts{grid-template-columns:minmax(0,1fr)}.go .btn{flex:1 1 100%}.after{padding-left:0}}
@media(prefers-reduced-motion:reduce){.led{animation:none}html{scroll-behavior:auto}}
`;

const tape = (t, alt) => `<div class="tape" role="img" aria-label="${attr(alt)}"><div class="press">${t.tape.press}<div class="combo"><kbd>X</kbd>+<kbd class="wide">SELECT</kbd></div></div><div class="film"><img src="/media/tape.jpg" width="1200" height="240" loading="lazy" alt=""></div><p class="clip">${t.tape.clip}</p></div>`;

function schema(t) {
  const url = SITE + t.path;
  return JSON.stringify({
    "@context": "https://schema.org",
    "@graph": [
      { "@type": "SoftwareApplication", "@id": `${SITE}/#app`, name: "3DS Recorder", url, description: t.description, applicationCategory: "MultimediaApplication", operatingSystem: "Nintendo 3DS, Luma3DS 13.2+", inLanguage: t.lang, isAccessibleForFree: true, offers: { "@type": "Offer", price: "0", priceCurrency: "USD" }, downloadUrl: CIA, license: `${REPO}/blob/main/LICENSE`, sameAs: [REPO], image: `${SITE}/media/og-${t.lang}.jpg`, screenshot: t.rows.map(([shot]) => `${SITE}/shots/${t.shots}/${shot}.png`), author: { "@type": "Person", name: "Max Bolhar" } },
      { "@type": "VideoObject", name: "3DS Recorder 2.0", description: t.promoText, thumbnailUrl: `${SITE}/media/promo.jpg`, contentUrl: `${SITE}/media/promo.mp4`, inLanguage: "en", uploadDate: "2026-12-07T00:00:00+02:00", duration: "PT49S" },
      { "@type": "FAQPage", inLanguage: t.lang, mainEntity: t.faq.map(([q, a]) => ({ "@type": "Question", name: q, acceptedAnswer: { "@type": "Answer", text: plain(a) } })) },
    ],
  }).replaceAll("<", "\\u003c");
}

function page(t) {
  const other = PAGES.find((p) => p !== t);
  return `<!doctype html>
<html lang="${t.lang}">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>${t.title}</title>
<meta name="description" content="${attr(t.description)}">
<link rel="canonical" href="${SITE}${t.path}">
${PAGES.map((p) => `<link rel="alternate" hreflang="${p.lang}" href="${SITE}${p.path}">`).join("\n")}
<link rel="alternate" hreflang="x-default" href="${SITE}/">
<link rel="icon" href="/favicon.ico" sizes="48x48">
<link rel="icon" href="/favicon.svg" type="image/svg+xml">
<link rel="icon" href="/favicon.png" type="image/png" sizes="96x96">
<link rel="apple-touch-icon" href="/apple-touch-icon.png">
<link rel="preload" href="/media/hero.jpg" as="image" fetchpriority="high">
<link rel="preload" href="/media/inter.woff2" as="font" type="font/woff2" crossorigin>
<meta name="theme-color" content="#ff4d4f">
<meta property="og:site_name" content="3DS Recorder">
<meta property="og:type" content="website">
<meta property="og:locale" content="${t.locale}">
<meta property="og:locale:alternate" content="${other.locale}">
<meta property="og:title" content="${attr(t.title)}">
<meta property="og:description" content="${attr(t.description)}">
<meta property="og:url" content="${SITE}${t.path}">
<meta property="og:image" content="${SITE}/media/og-${t.lang}.jpg">
<meta property="og:image:width" content="1200">
<meta property="og:image:height" content="630">
<meta name="twitter:card" content="summary_large_image">
<script type="application/ld+json">${schema(t)}</script>
<style>${CSS}</style>
</head>
<body>
<header class="red"><div class="in">
<a class="brand" href="${t.path}">${LOGO}3DS Recorder</a>
<a class="nav" href="#features">${t.nav.features}</a><a class="nav" href="#install">${t.nav.install}</a><a class="nav" href="#faq">${t.nav.faq}</a>
<a href="${other.path}" lang="${other.lang}" hreflang="${other.lang}">${t.other}</a>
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
<footer class="band red"><div class="in">
<h2>${t.endTitle}</h2>
<div class="go"><a class="btn" href="${CIA}">${t.download}</a><a class="btn line" href="${t.readme}">${t.source}</a></div>
<ul><li><a href="${t.guide}">${t.guideLink}</a></li><li><a href="${REPO}/releases">${t.releases}</a></li><li><a href="${REPO}/issues">${t.report}</a></li><li><a href="https://ko-fi.com/maksymbolhar">${t.support} (Ko-fi)</a></li><li><a href="https://send.monobank.ua/jar/9jJDGho7H8">${t.jar}</a></li><li><a href="https://uagamehub.com/">${t.hub}</a></li></ul>
<p class="small">${t.made}. ${t.legal}</p>
</div></footer>
<script>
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
}
cpSync("../docs/qr-latest-cia.png", "dist/shots/qr.png");
writeFileSync("dist/404.html", `<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1"><meta name="robots" content="noindex"><title>${en.lost}</title><link rel="icon" href="/favicon.svg" type="image/svg+xml"><style>${CSS}body{background:var(--red)}</style></head><body><main class="band"><div class="in"><h1>${en.lost}</h1><div class="go"><a class="btn" href="/">${en.home}</a><a class="btn line" href="/uk/" lang="uk">Українською</a></div></div></main></body></html>
`);
writeFileSync("dist/favicon.svg", LOGO.replace("<svg ", '<svg xmlns="http://www.w3.org/2000/svg" '));
for (const icon of ["favicon.ico", "favicon.png", "apple-touch-icon.png"]) renameSync(`dist/media/${icon}`, `dist/${icon}`);
writeFileSync("dist/_headers", "/media/*\n  Cache-Control: public, max-age=86400\n/shots/*\n  Cache-Control: public, max-age=86400\n");
writeFileSync("dist/robots.txt", `User-agent: *\nAllow: /\n\nSitemap: ${SITE}/sitemap.xml\n`);
const links = PAGES.map((p) => `<xhtml:link rel="alternate" hreflang="${p.lang}" href="${SITE}${p.path}"/>`).join("") + `<xhtml:link rel="alternate" hreflang="x-default" href="${SITE}/"/>`;
writeFileSync("dist/sitemap.xml", `<?xml version="1.0" encoding="UTF-8"?>
<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9" xmlns:xhtml="http://www.w3.org/1999/xhtml">
${PAGES.map((p) => `  <url><loc>${SITE}${p.path}</loc>${links}</url>`).join("\n")}
</urlset>
`);
