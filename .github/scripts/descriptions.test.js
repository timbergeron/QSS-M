"use strict";
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { parseCSV, normalizeText, namesFromCell, buildEntries, validate, render, serialize, main } = require("./descriptions.js");

const HEADER = "Engine,Δ,Console Variables,Category,Type,Short Description,Description,Short JSON Description\n";
const row = (engine, name, type, short, long = short) =>
  [engine, "", name, "", type, short, long, ""].map(v => `"${v.replace(/"/g, '""')}"`).join(",") + "\n";

function bulk(n) {
  let s = "";
  for (let i = 0; i < n; i++) s += row("QSS-M", `cvar_${String(i).padStart(3, "0")} "0"`, "Variable", `Does thing ${i}.`);
  return s;
}

test("CSV parser handles quotes, embedded newlines and CRLF", () => {
  assert.deepEqual(parseCSV('a,"b ""q"", c","x\r\ny"\r\n1,2,3'), [["a", 'b "q", c', "x\r\ny"], ["1", "2", "3"]]);
  assert.throws(() => parseCSV('"open'), /Unterminated/);
});

test("text is folded to Quake's printable ASCII", () => {
  assert.equal(normalizeText("map’s “x” 1–8 — a b…", { multiline: false, where: "t" }),
    "map's \"x\" 1-8 - a b...");
  assert.equal(normalizeText("one\r\n\r\n\r\ntwo  three\n", { multiline: true, where: "t" }), "one\n\ntwo three");
  assert.equal(normalizeText("one\ntwo", { multiline: false, where: "t" }), "one two");
  assert.throws(() => normalizeText("café", { multiline: false, where: "row 9" }), /row 9: unsupported character U\+00e9/);
});

test("names drop defaults and split paired commands", () => {
  assert.deepEqual(namesFromCell('allow_download "2"'), ["allow_download"]);
  assert.deepEqual(namesFromCell("-back, +back"), ["-back", "+back"]);
});

test("rows are filtered, ranked by engine then type, and sorted", () => {
  const csv = HEADER +
    row("Quake 1.09", "name", "Command", "Old wording.") +
    row("QSS-M", 'name "player"', "Variable", "New wording.", "Long new wording.") +
    row("QSS-M", "sv_settimer", "Command", "Command wording.") +
    row("QSS-M", "sv_settimer", "Variable", "Variable wording.") +
    row("QSS-M", "%a", "Chat", "Armor macro.") +
    row("QSS-M", "*pm_friction", "Variable", "Serverinfo key.") +
    row("QSS-M", "-condebug", "Startup", "Logs the console.") +
    row("QSS-M", "", "Variable", "No name.") +
    row("QSS-M", "Alpha", "Variable", "Sorted first.");
  const { entries, skipped, conflicts } = buildEntries(csv);
  assert.deepEqual(entries, [
    { name: "-condebug", short: "Logs the console." },
    { name: "Alpha", short: "Sorted first." },
    { name: "name", short: "New wording.", long: "Long new wording." },
    { name: "sv_settimer", short: "Variable wording." },
  ]);
  assert.deepEqual(skipped, ["*pm_friction"]);
  assert.deepEqual(conflicts.sort(), ["name", "sv_settimer"]);
});

test("a single-name row beats a shared +/- row, and shared pairs are listed", () => {
  const csv = HEADER +
    row("QSS-M", "-voip, +voip", "Command", "Starts push-to-talk.") +
    row("QSS", "-voip", "Command", "Stops transmitting.") +
    row("Quake 1.09", "-back, +back", "Command", "Stops moving backward.");
  const { entries, shared } = buildEntries(csv);
  assert.deepEqual(entries.map(e => [e.name, e.short]), [
    ["+back", "Stops moving backward."], ["+voip", "Starts push-to-talk."],
    ["-back", "Stops moving backward."], ["-voip", "Stops transmitting."],
  ]);
  assert.deepEqual(shared, ["-back/+back"]);
});

test("missing columns are reported by name", () => {
  assert.throws(() => buildEntries("Engine,Console Variables,Type,Description\nx,y,z,w\n"), /Short Description/);
});

test("validator rejects tampering, bad text and unsorted names", () => {
  const { entries } = buildEntries(HEADER + bulk(120));
  const good = render(entries, null, 1000);
  validate(good);
  const clone = () => JSON.parse(JSON.stringify(good));
  let c = clone(); c.entries[0].short = "edited"; assert.throws(() => validate(c), /Digest/);
  c = clone(); c.entries[0].short = "x".repeat(200); assert.throws(() => validate(c), /short description/);
  c = clone(); c.entries[0].long = "café"; assert.throws(() => validate(c), /long description/);
  c = clone(); [c.entries[0], c.entries[1]] = [c.entries[1], c.entries[0]]; assert.throws(() => validate(c), /unsorted/);
  c = clone(); c.generated_at = 0; assert.throws(() => validate(c), /generated_at/);
});

test("an unchanged export keeps its generated_at", () => {
  const { entries } = buildEntries(HEADER + bulk(120));
  const first = render(entries, null, 1000);
  assert.equal(render(entries, first, 2000).generated_at, 1000);
  const changed = buildEntries(HEADER + bulk(121)).entries;
  assert.equal(render(changed, first, 2000).generated_at, 2000);
});

test("CLI writes only on change and validates offline", async t => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "descs-"));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const csv = path.join(dir, "sheet.csv"), out = path.join(dir, "out.json");
  fs.writeFileSync(csv, HEADER + bulk(120));
  const log = t.mock.method(console, "log", () => {});
  await main(["--input", csv, "--output", out]);
  const written = fs.readFileSync(out, "utf8");
  assert.equal(written, serialize(JSON.parse(written)));
  await main(["--validate", "--output", out]);
  fs.writeFileSync(csv, HEADER + bulk(121));
  process.exitCode = 0;
  await main(["--check", "--input", csv, "--output", out]);
  assert.equal(process.exitCode, 3);
  process.exitCode = 0;
  assert.equal(fs.readFileSync(out, "utf8"), written);
  log.mock.restore();
});
