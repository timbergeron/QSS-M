#!/usr/bin/env node
"use strict";

// Builds Misc/qssm_pak/misc/descriptions.json from the "All" tab of the QSS-M
// cvar sheet. The engine reads it for menu tooltips, `describe` and the
// one-line help printed under a bare cvar query. See Misc/descriptions.md.

const fs = require("node:fs");
const path = require("node:path");
const crypto = require("node:crypto");

const SHEET_ID = "1ubOuromaXpZonfL-eJ-KA7q-xSRiBBuSvxahzF-uFOY";
const SOURCE = `https://docs.google.com/spreadsheets/d/${SHEET_ID}/gviz/tq?tqx=out:csv&sheet=All`;
const OUTPUT_PATH = "Misc/qssm_pak/misc/descriptions.json";
const SCHEMA = 1;
const SHORT_LIMIT = 160;
const LONG_LIMIT = 4096;
const TYPES = ["Variable", "Command", "Startup"];	// Chat macros, keys and shortcuts are not lookups
const ENGINES = ["QSS-M", "QSS", "Quakespasm", "Fitzquake", "Quake 1.09"];	// most specific first
const NAME_RE = /^[-+]?[A-Za-z_][A-Za-z0-9_]*$/;

// Quake's console font only has printable ASCII.
const CHAR_MAP = new Map([
  ["‘", "'"], ["’", "'"], ["“", '"'], ["”", '"'],
  [" ", " "], [" ", " "], [" ", " "],
  ["‐", "-"], ["‑", "-"], ["‒", "-"], ["–", "-"], ["—", "-"], ["−", "-"],
  ["×", "x"], ["≈", "~"], ["…", "..."], ["•", "*"], ["\t", " "],
]);

function parseCSV(text) {
  const rows = [];
  let row = [], field = "", quoted = false;
  text = text.replace(/^﻿/, "");
  for (let i = 0; i < text.length; i++) {
    const c = text[i];
    if (quoted) {
      if (c === '"' && text[i + 1] === '"') { field += '"'; i++; }
      else if (c === '"') quoted = false;
      else field += c;
    } else if (c === '"') quoted = true;
    else if (c === ",") { row.push(field); field = ""; }
    else if (c === "\n" || c === "\r") {
      if (c === "\r" && text[i + 1] === "\n") i++;
      row.push(field); rows.push(row); row = []; field = "";
    } else field += c;
  }
  if (quoted) throw new Error("Unterminated quoted CSV field");
  if (field || row.length) { row.push(field); rows.push(row); }
  return rows;
}

function normalizeText(raw, { multiline, where }) {
  let s = raw.replace(/\r\n?/g, "\n");
  s = [...s].map(c => CHAR_MAP.get(c) ?? c).join("");
  const bad = [...s].find(c => c !== "\n" && (c < " " || c > "~"));
  if (bad) throw new Error(`${where}: unsupported character U+${bad.codePointAt(0).toString(16).padStart(4, "0")}; add it to CHAR_MAP`);
  s = s.split("\n").map(l => l.replace(/ +/g, " ").trim()).join("\n").replace(/\n{3,}/g, "\n\n").trim();
  return multiline ? s : s.replace(/\n+/g, " ");
}

// "allow_download "2"" -> ["allow_download"]; "-back, +back" -> ["-back", "+back"]
function namesFromCell(cell) {
  return cell.split(",").map(part => part.trim().split(/\s+/)[0]).filter(Boolean);
}

function column(header, name) {
  const i = header.findIndex(h => h.trim().toLowerCase() === name.toLowerCase());
  if (i < 0) throw new Error(`Sheet is missing the "${name}" column`);
  return i;
}

// A row naming one thing beats a shared "-back, +back" row (whose text only
// fits one half), then the most specific engine, then Variable/Command/Startup.
function rank(engine, type, shared) {
  const e = ENGINES.indexOf(engine.replace(/^\*/, "").trim());
  return ((shared ? 1 : 0) * (ENGINES.length + 1) + (e < 0 ? ENGINES.length : e)) * TYPES.length + TYPES.indexOf(type);
}

function buildEntries(csvText) {
  const rows = parseCSV(csvText);
  if (rows.length < 2) throw new Error("Sheet export is empty");
  const header = rows[0];
  const col = {
    engine: column(header, "Engine"), name: column(header, "Console Variables"),
    type: column(header, "Type"), short: column(header, "Short Description"),
    long: column(header, "Description"),
  };
  const chosen = new Map(), skipped = [], conflicts = [], shared = [];
  rows.slice(1).forEach((row, index) => {
    const cell = (row[col.name] || "").trim(), type = (row[col.type] || "").trim();
    if (!cell || !TYPES.includes(type)) return;
    const where = `row ${index + 2} (${cell})`;
    const short = normalizeText(row[col.short] || "", { multiline: false, where });
    const long = normalizeText(row[col.long] || "", { multiline: true, where });
    if (!short) return;
    const names = namesFromCell(cell);
    for (const name of names) {
      if (!NAME_RE.test(name)) { skipped.push(name); continue; }
      const key = name.toLowerCase(), r = rank(row[col.engine] || "", type, names.length > 1);
      const prev = chosen.get(key);
      if (prev && prev.short !== short) conflicts.push(name);
      if (!prev || r < prev.rank) chosen.set(key, { rank: r, name, short, long });
    }
  });
  // Paired names that still share one text: the wording fits only one half.
  const byText = new Map();
  for (const e of chosen.values()) byText.set(e.short, [...(byText.get(e.short) || []), e.name]);
  for (const names of byText.values())
    if (names.length > 1 && names.every(n => /^[-+]/.test(n))) shared.push(names.join("/"));
  const entries = [...chosen.values()]
    .sort((a, b) => (a.name.toLowerCase() < b.name.toLowerCase() ? -1 : 1))
    .map(({ name, short, long }) => (long && long !== short ? { name, short, long } : { name, short }));
  return { entries, skipped, conflicts, shared };
}

const digest = entries => crypto.createHash("sha256").update(JSON.stringify(entries)).digest("hex");

function validate(catalog) {
  if (!catalog || catalog.schema !== SCHEMA) throw new Error(`Expected schema ${SCHEMA}`);
  if (!Number.isSafeInteger(catalog.generated_at) || catalog.generated_at <= 0) throw new Error("Bad generated_at");
  const { entries } = catalog;
  if (!Array.isArray(entries) || entries.length < 100) throw new Error("Too few entries");
  entries.forEach((e, i) => {
    const where = `entry ${i} (${e && e.name})`;
    if (!e || typeof e.name !== "string" || !NAME_RE.test(e.name)) throw new Error(`${where}: bad name`);
    if (i && entries[i - 1].name.toLowerCase() >= e.name.toLowerCase()) throw new Error(`${where}: duplicate or unsorted`);
    if (typeof e.short !== "string" || !e.short || e.short.length > SHORT_LIMIT || /[^\x20-\x7e]/.test(e.short))
      throw new Error(`${where}: short description must be 1-${SHORT_LIMIT} printable ASCII characters`);
    if (e.long !== undefined && (typeof e.long !== "string" || !e.long || e.long.length > LONG_LIMIT || /[^\x20-\x7e\n]/.test(e.long)))
      throw new Error(`${where}: long description must be 1-${LONG_LIMIT} printable ASCII characters`);
    for (const k of Object.keys(e)) if (!["name", "short", "long"].includes(k)) throw new Error(`${where}: unknown key ${k}`);
  });
  if (catalog.digest !== digest(entries)) throw new Error("Digest does not match entries; regenerate the file");
  return catalog;
}

function render(entries, previous, now = Math.floor(Date.now() / 1000)) {
  const d = digest(entries);
  // An unchanged export keeps its timestamp, so rebuilding never looks newer.
  const generated_at = previous && previous.digest === d ? previous.generated_at : now;
  return { schema: SCHEMA, source: SOURCE, generated_at, digest: d, entries };
}

function serialize(catalog) {
  return `${JSON.stringify(catalog, null, 1)}\n`;
}

function readCatalog(file) {
  try { return JSON.parse(fs.readFileSync(file, "utf8")); }
  catch (e) { if (e.code === "ENOENT") return null; throw e; }
}

async function fetchSheet(url = SOURCE) {
  const res = await fetch(url, { redirect: "follow", signal: AbortSignal.timeout(30000) });
  if (!res.ok) throw new Error(`Sheet export failed: HTTP ${res.status}`);
  return res.text();
}

async function main(args) {
  const root = path.resolve(__dirname, "../..");
  let input = null, mode = "update", output = path.join(root, OUTPUT_PATH);
  for (let i = 0; i < args.length; i++) {
    switch (args[i]) {
      case "--validate": mode = "validate"; break;
      case "--check": mode = "check"; break;
      case "--input": input = path.resolve(args[++i]); break;
      case "--output": output = path.resolve(args[++i]); break;
      default: throw new Error("Usage: descriptions.js [--input sheet.csv] [--output file] [--check] | --validate");
    }
  }
  const previous = readCatalog(output);
  if (mode === "validate") {
    validate(previous);
    console.log(`${path.relative(root, output)}: ${previous.entries.length} entries, valid.`);
    return;
  }
  const { entries, skipped, conflicts, shared } = buildEntries(input ? fs.readFileSync(input, "utf8") : await fetchSheet());
  const catalog = validate(render(entries, previous));
  const changed = !previous || previous.digest !== catalog.digest;
  if (skipped.length) console.log(`Skipped ${skipped.length} non-lookup names: ${skipped.join(" ")}`);
  if (shared.length) console.log(`${shared.length} +/- pairs share one description; reword it to cover both or add a row per half: ${shared.join(" ")}`);
  if (conflicts.length) console.log(`Resolved ${conflicts.length} differing duplicates by engine/type rank: ${[...new Set(conflicts)].join(" ")}`);
  console.log(`${entries.length} entries; ${changed ? "changed" : "unchanged"} (digest ${catalog.digest.slice(0, 12)}).`);
  if (mode === "check") { if (changed) process.exitCode = 3; return; }
  if (changed) {
    fs.writeFileSync(`${output}.tmp`, serialize(catalog));
    fs.renameSync(`${output}.tmp`, output);
    console.log(`Wrote ${path.relative(root, output)}. Rebuild qssm.pak to ship it.`);
  }
}

if (require.main === module) main(process.argv.slice(2)).catch(e => { console.error(e.message); process.exitCode = 1; });
module.exports = { SOURCE, OUTPUT_PATH, parseCSV, normalizeText, namesFromCell, buildEntries, digest, validate, render, serialize, main };
