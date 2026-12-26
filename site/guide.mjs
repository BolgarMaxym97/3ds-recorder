// docs/guide.md and docs/guide.uk.md as HTML for /guide/ and /uk/guide/: the same words as on GitHub.
// Only the Markdown those files use: headings, paragraphs, lists of one level, tables of pictures in
// <p align="center">, **bold**, *italic*, `code` and links. Anything else stops the build.
import { readFileSync } from "node:fs";

const DOCS = "https://github.com/BolgarMaxym97/3ds-recorder/blob/main/docs";
const PAGES = { "../README.md": "/", "../README.uk.md": "/uk/", "guide.md": "/guide/", "guide.uk.md": "/uk/guide/" };

const esc = (s) => s.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;");

function address(href) {
  if (/^https:\/\//.test(href)) return href;
  if (PAGES[href]) return PAGES[href];
  if (/^[\w.-]+\.md$/.test(href)) return `${DOCS}/${href}`;
  throw new Error(`guide: where does "${href}" lead?`);
}

function inline(text) {
  const codes = [];
  return esc(text)
    .replace(/`([^`]+)`/g, (_, code) => `\u0000${codes.push(code) - 1}\u0000`)
    .replace(/\[([^\]]+)\]\(([^)]+)\)/g, (_, label, href) => `<a href="${address(href)}">${label}</a>`)
    .replace(/\*\*([^*]+)\*\*/g, "<b>$1</b>")
    .replace(/\*([^*\s][^*]*)\*/g, "<i>$1</i>")
    .replace(/\u0000(\d+)\u0000/g, (_, i) => `<code>${codes[i]}</code>`);
}

export function guide(file) {
  const blocks = readFileSync(file, "utf8").trim().split(/\n{2,}/);
  const sections = [];
  const shots = [];
  let title = "";
  let lead = "";
  const html = [];
  for (const block of blocks) {
    if (block.startsWith("# ")) title = block.slice(2);
    else if (block.startsWith("[←")) continue; // GitHub's own navigation
    else if (block.startsWith("## ")) {
      const id = `s${sections.length + 1}`;
      sections.push([id, inline(block.slice(3))]);
      html.push(`<h2 id="${id}">${inline(block.slice(3))}</h2>`);
    } else if (block.startsWith("<p align")) {
      const images = [...block.matchAll(/<img src="screenshots\/([\w/-]+\.png)" width="\d+" alt="([^"]*)">/g)];
      if (!images.length) throw new Error(`guide: no pictures in ${block}`);
      shots.push(...images.map((m) => m[1]));
      html.push(`<p class="pics">${images.map(([, src, alt]) => `<img src="/shots/${src}" width="400" height="480" loading="lazy" alt="${alt}">`).join("")}</p>`);
    } else if (block.startsWith("- ")) {
      const items = block.split(/\n(?=- )/).map((item) => item.slice(2).replace(/\s*\n\s*/g, " "));
      html.push(`<ul>${items.map((item) => `<li>${inline(item)}</li>`).join("")}</ul>`);
    } else if (/^(#|\||>|```|\d+\. |<)/.test(block)) {
      throw new Error(`guide: Markdown this page does not know: ${block.slice(0, 60)}`);
    } else {
      const text = inline(block.replace(/\s*\n\s*/g, " "));
      if (lead) html.push(`<p>${text}</p>`);
      else lead = text;
    }
  }
  return { title, lead, sections, shots, body: html.join("\n") };
}
