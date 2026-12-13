// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments
// The SONG panel as the browser builds it (editor.html's UI half, which web/test_web.mjs does not reach: it
// evaluates only the protocol block). This locks the proportional timeline markup. Run from the repo root:
//   node web/test_song_dom.mjs
import vm from "node:vm";
import { fileURLToPath } from "node:url";
import { readFileSync } from "node:fs";
import { join } from "node:path";

const HERE = fileURLToPath(new URL(".", import.meta.url));
let fails = 0;
const ok = (c, what) => { console.log(`${what.padEnd(64)} ${c ? "ok" : "FAIL"}`); if (!c) fails++; };

/* a DOM just big enough: element tree, class list, attributes, value, textContent */
class Elem {
  constructor(tag) { this.tagName = tag.toUpperCase(); this.attrs = {}; this.children = []; this._text = ""; this.parent = null; this._cls = new Set(); this.dataset = {}; this.value = ""; this.checked = false; this._listeners = {}; }
  addEventListener(t, fn) { (this._listeners[t] = this._listeners[t] || []).push(fn); }
  removeEventListener() {}
  fire(t, ev) { (this._listeners[t] || []).forEach((f) => f(ev)); }
  setAttribute(k, v) { this.attrs[k] = String(v); if (k === "class") this.className = v; if (k.startsWith("data-")) this.dataset[k.slice(5)] = v; }
  getAttribute(k) { return k in this.attrs ? this.attrs[k] : null; }
  get classList() { const s = this._cls; return { add: (c) => s.add(c), remove: (c) => s.delete(c), toggle: (c, on) => { if (on === undefined) { if (s.has(c)) s.delete(c); else s.add(c); } else on ? s.add(c) : s.delete(c); }, contains: (c) => s.has(c) }; }
  get className() { return [...this._cls].join(" "); }
  set className(v) { this._cls = new Set(String(v).split(/\s+/).filter(Boolean)); this.className ? this.attrs.class = this.className : delete this.attrs.class; }
  get textContent() { return this._text; }
  set textContent(v) { this._text = String(v); }
  append(...ks) { for (const k of ks.flat(9)) { if (k instanceof Elem) { k.parent = this; this.children.push(k); } else if (k != null && k !== false && k !== "") this.children.push({ text: () => String(k), parent: this }); } }
  prepend(...ks) { const n = this.children.length; this.append(...ks); this.children.unshift(...this.children.splice(n)); }
  replaceChildren(...ks) { for (const c of this.children) c.parent = null; this.children = []; this._text = ""; this.append(...ks); }
  contains(n) { for (let e = n; e; e = e.parent) if (e === this) return true; return false; }
  querySelectorAll(sel) { const [, tag, at] = /^(\w+)\[([\w-]+)]$/.exec(sel) || []; const key = at && at.startsWith("data-") ? at.slice(5) : at; const out = []; const walk = (e) => { if (!tag || (e.tagName === tag.toUpperCase() && e.dataset[key] !== undefined)) out.push(e); e.children.forEach((c) => c instanceof Elem && walk(c)); }; walk(this); return out; }
  get outerHTML() {
    const a = Object.entries(this.attrs).map(([k, v]) => ` ${k}="${v}"`).join("");
    const inr = this._text + this.children.map((c) => (c instanceof Elem ? c.outerHTML : c.text())).join("");
    return `<${this.tagName.toLowerCase()}${a}>${inr}</${this.tagName.toLowerCase()}>`;
  }
}
const byId = new Map();
const document = { createElement: (t) => new Elem(t), getElementById: (id) => byId.get(id), documentElement: new Elem("html") };
const active = null;

/* the page's own helpers, sliced out of editor.html: the protocol block (for CMD / parse) and the SONG UI half */
const html = readFileSync(join(HERE, "editor.html"), "utf8");
const pa = html.indexOf("/*PROTO-BEGIN*/"), pb = html.indexOf("/*PROTO-END*/");
const proto = html.slice(pa, pb);
const ui = html.slice(html.indexOf("/* ===================================================================== UI === */"));
const cut = (name) => { const i = ui.indexOf(`function ${name}(`); const j = ui.indexOf("\n}\n", i); return ui.slice(i, j + 3); };
const oneLine = (name) => { const i = ui.indexOf(`function ${name}(`); return ui.slice(i, ui.indexOf("\n", i)); };
const el = (() => { const i = ui.indexOf("const el = (tag"); return ui.slice(i, ui.indexOf("\n};\n", i) + 3); })();
const half = (name) => { const i = ui.indexOf(`const ${name} = `); return ui.slice(i, ui.indexOf("\n", i)); };
const src = [
  proto,
  el,
  half("SONG2_PAUSE"), oneLine("song2EntryText"), cut("song2DivFactor"), cut("song2Unit"),
  cut("song2Lane"), cut("song2Section"), cut("renderSong2"),
].join("\n");
const sandbox = { document, $: (id) => byId.get(id), get activeElement() { return active; }, dev: null, t: (k) => k,
  song2Play: () => {}, song2DelSection: () => {}, song2SetSection: () => {}, song2AddSection: () => {},
  navigator: {}, performance: { now: () => 0 }, matchMedia: () => ({ addEventListener() {} }) };
const V = vm.runInNewContext(src + "\n;({ song2EntryText, song2DivFactor, song2Unit, song2Lane, song2Section, renderSong2 })",
  sandbox, {});

const panel = new Elem("div");
const sections = new Elem("div");
byId.set("song2-panel", panel);
byId.set("song2-sections", sections);
byId.set("song2-status", new Elem("span"));
byId.set("song2-stop", new Elem("button"));
byId.set("song2-addsection", new Elem("button"));

const lane = (entries) => ({ n: entries.length, entries });
const row = () => new Array(16).fill(16);
const dev = {
  info: { song: 1 },
  song2: {
    nsec: 1, playing: false, cur: 127, div: [2, 2, 2, 2],
    len: [row(), row(), row(), row()],
    counts: [[1, 1, 1, 1]],
    sections: [[lane([0]), lane([0]), lane([0]), lane([0])]],
  },
};
sandbox.dev = dev;

const chipText = (c) => c.children[+c.value].textContent;
const stripsOf = (sec) => sec.children.filter((c) => c instanceof Elem && c.classList.contains("songlane"))
  .map((ln) => ln.children.find((c) => c instanceof Elem && c.classList.contains("songstrip")));
const chipsOf = (sec) => stripsOf(sec).flatMap((s) => s.children.filter((c) => c.classList.contains("songchip")));
const addsOf = (sec) => stripsOf(sec).flatMap((s) => s.children.filter((c) => c.classList.contains("songaddchip")));

/* one rendered section: 4 lanes, a chip and an add select each */
V.renderSong2();
ok(panel.hidden === false, "song dom: the panel shows with the capability");
ok(sections.children.length === 1, "song dom: one section block for nsec 1");
let sec = sections.children[0];
ok(sec.classList.contains("songsec") && stripsOf(sec).length === 4, "song dom: the section has four track lanes");
let chips = chipsOf(sec), adds = addsOf(sec);
ok(chips.length === 4 && adds.length === 4, "song dom: one chip and one add select per lane");
ok(chips.every((c) => c.getAttribute("style") === "width:100%"), "song dom: a lone entry fills the lane (width 100%)");
ok(chips.every((c) => chipText(c) === "1"), "song dom: a sequence chip shows its short text (1)");
ok(adds.every((a) => a.children[0].textContent === "＋" && a.children[0].getAttribute("label") === "songAddEntry"),
  "song dom: the trailing add select has the disabled ＋ placeholder");
ok(V.song2EntryText(0) === "1" && V.song2EntryText(9) === "–2" && V.song2EntryText(15) === "–32",
  "song dom: entry text is SEQ n, then –PAUSE");

/* a pause entry in lane 0 */
dev.song2.sections[0][0] = lane([0, 9]);
V.renderSong2();
sec = sections.children[0];
chips = chipsOf(sec);
ok(chips.length === 5, "song dom: the extra entry adds a chip");
ok(chipText(chips[0]) === "1" && chipText(chips[1]) === "–2", "song dom: the second chip is the pause at –2");
ok(chips[1].classList.contains("pause") && chips[1].getAttribute("title") === "PAUSE 2",
  "song dom: a pause chip carries .pause and its PAUSE title");

/* playing: the current section is marked and editing is disabled */
dev.song2.playing = true; dev.song2.cur = 0;
V.renderSong2();
sec = sections.children[0];
const head = sec.children[0];
ok(sec.classList.contains("playing"), "song dom: the current section carries .playing");
ok(chipsOf(sec).every((c) => c.disabled === true) && addsOf(sec).every((a) => a.disabled === true),
  "song dom: chips and the add selects are disabled while playing");
ok(head.children[1].disabled === true && head.children[2].disabled === true,
  "song dom: the section's play and delete buttons are disabled while playing");
ok(byId.get("song2-stop").disabled === false, "song dom: #song2-stop is enabled while playing");
ok(byId.get("song2-status").textContent.includes("1"), "song dom: the status names the current section");

/* no capability: hidden and empty */
dev.info.song = 0;
V.renderSong2();
ok(panel.hidden === true && sections.children.length === 0, "song dom: no capability hides the panel and its sections");

console.log(fails ? `SONG DOM TESTS FAILED (${fails})` : "song dom tests passed");
process.exit(fails ? 1 : 0);
