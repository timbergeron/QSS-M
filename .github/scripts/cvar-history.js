#!/usr/bin/env node
"use strict";

// Builds and validates Misc/qssm_pak/misc/history.json — the first-seen date,
// originating engine, and QSS-M release version of every cvar and command
// registered in Quake/**/*.c. The engine reads it for `cvarlist -l`, `cmdlist -l`,
// `whatsnew`, and the provenance line in `describe`.

const fs = require("node:fs");
const path = require("node:path");
const crypto = require("node:crypto");
const { execFileSync, spawn } = require("node:child_process");

const OUTPUT_PATH = "Misc/qssm_pak/misc/history.json";
const SCHEMA = 1;
const ENGINES = ["QSS-M", "QSS", "QuakeSpasm", "Quake/FitzQuake"];
const KINDS = ["cvar", "cmd"];
const DATE_RE = /^\d{4}-\d{2}-\d{2}$/;
const VERSION_RE = /^(\d+)\.(\d+)\.(\d+)$/;
const NAME_RE = /^[-+]?[A-Za-z0-9_]+$/;
const QSS_R7_MARKER = "All changes present in QSS-R7";

function localToday(now = new Date()) {
  const y = String(now.getFullYear()).padStart(4, "0");
  const m = String(now.getMonth() + 1).padStart(2, "0");
  const d = String(now.getDate()).padStart(2, "0");
  return `${y}-${m}-${d}`;
}

function compareNames(a, b) {
  const al = a.toLowerCase();
  const bl = b.toLowerCase();
  if (al < bl) return -1;
  if (al > bl) return 1;
  if (a < b) return -1;
  if (a > b) return 1;
  return 0;
}

function compareSemver(a, b) {
  const ma = VERSION_RE.exec(a);
  const mb = VERSION_RE.exec(b);
  if (!ma || !mb) return a < b ? -1 : a > b ? 1 : 0;
  for (let i = 1; i <= 3; i++) {
    const diff = Number(ma[i]) - Number(mb[i]);
    if (diff !== 0) return diff;
  }
  return 0;
}

// Strip C comments and #if 0 blocks while preserving string literals and line count.
function stripCCommentsAndDeadIf0(src) {
  let out = "";
  let i = 0;
  const n = src.length;
  while (i < n) {
    const c = src[i];
    if (c === '"' || c === "'") {
      const quote = c;
      out += c;
      i++;
      while (i < n) {
        const ch = src[i];
        out += ch;
        i++;
        if (ch === "\\" && i < n) {
          out += src[i];
          i++;
        } else if (ch === quote) {
          break;
        }
      }
      continue;
    }
    if (c === "/" && src[i + 1] === "/") {
      while (i < n && src[i] !== "\n") i++;
      continue;
    }
    if (c === "/" && src[i + 1] === "*") {
      i += 2;
      while (i < n && !(src[i] === "*" && src[i + 1] === "/")) {
        if (src[i] === "\n") out += "\n";
        i++;
      }
      i += 2;
      continue;
    }
    out += c;
    i++;
  }

  // Remove #if 0 ... #endif blocks (supporting nested #if/#ifdef/#ifndef).
  const lines = out.split(/\r?\n/);
  const kept = [];
  let deadDepth = 0;
  let ifDepth = 0;
  for (const line of lines) {
    const trimmed = line.trim();
    if (deadDepth > 0) {
      if (/^#\s*if\b/.test(trimmed)) {
        deadDepth++;
      } else if (/^#\s*endif\b/.test(trimmed)) {
        deadDepth--;
      } else if (deadDepth === 1 && /^#\s*(else|elif)\b/.test(trimmed)) {
        if (/^#\s*elif\s+0\s*$/.test(trimmed)) {
          // stay dead
        } else {
          deadDepth = 0;
          ifDepth++;
        }
      }
      kept.push("");
      continue;
    }
    if (/^#\s*if\s+0\s*$/.test(trimmed)) {
      deadDepth = 1;
      kept.push("");
      continue;
    }
    if (/^#\s*if\b/.test(trimmed)) {
      ifDepth++;
    } else if (/^#\s*endif\b/.test(trimmed) && ifDepth > 0) {
      ifDepth--;
    }
    kept.push(line);
  }
  return kept.join("\n");
}

// Extract registered cvars and user-facing commands from a map of { filepath: text }.
function extractFromSources(sourceMap) {
  const cleanedFiles = new Map();
  const cvarDefsByFile = new Map();
  const cvarDefsGlobal = new Map();
  const cvarArrays = new Map();
  const stringArrays = new Map();
  const structNameArrays = new Map();

  for (const [file, raw] of sourceMap.entries()) {
    const clean = stripCCommentsAndDeadIf0(raw);
    cleanedFiles.set(file, clean);

    const fileDefs = new Map();
    cvarDefsByFile.set(file, fileDefs);

    const singleCvarRe = /\bcvar_t\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*\{\s*"([^"]+)"/g;
    let m;
    while ((m = singleCvarRe.exec(clean))) {
      fileDefs.set(m[1], m[2]);
      if (!cvarDefsGlobal.has(m[1])) cvarDefsGlobal.set(m[1], m[2]);
    }

    const arrCvarRe = /\bcvar_t\s+([A-Za-z_][A-Za-z0-9_]*)\s*\[\s*\d*\s*\]\s*=\s*\{([\s\S]*?)\};/g;
    while ((m = arrCvarRe.exec(clean))) {
      const names = [];
      const itemRe = /\{\s*"([^"]+)"/g;
      let im;
      while ((im = itemRe.exec(m[2]))) names.push(im[1]);
      if (names.length) cvarArrays.set(m[1], names);
    }

    const strArrRe = /\bchar\s+([A-Za-z_][A-Za-z0-9_]*)\s*\[[^\]]*\]\s*(?:\[[^\]]*\]\s*)?=\s*\{([\s\S]*?)\};/g;
    while ((m = strArrRe.exec(clean))) {
      const names = [];
      const itemRe = /"([^"]+)"/g;
      let im;
      while ((im = itemRe.exec(m[2]))) names.push(im[1]);
      if (names.length) stringArrays.set(m[1], names);
    }

    const structArrRe = /\bstruct\b[^{]*\{[^}]*\bname\b[^}]*\}\s*([A-Za-z_][A-Za-z0-9_]*)\s*\[\s*\d*\s*\]\s*=\s*\{([\s\S]*?)\};/g;
    while ((m = structArrRe.exec(clean))) {
      const names = [];
      const itemRe = /\{\s*"([^"]+)"/g;
      let im;
      while ((im = itemRe.exec(m[2]))) names.push(im[1]);
      if (names.length) structNameArrays.set(m[1], names);
    }
  }

  const cvars = new Set();
  const cmds = new Set();

  for (const [file, clean] of cleanedFiles.entries()) {
    const fileDefs = cvarDefsByFile.get(file);

    // Cvar_RegisterVariable (&ident) or FitzQuake's 2-arg Cvar_RegisterVariable (&ident, cb)
    const regVarRe = /\bCvar_RegisterVariable\s*\(\s*&([A-Za-z_][A-Za-z0-9_]*)\s*(?:,|\))/g;
    let m;
    while ((m = regVarRe.exec(clean))) {
      const name = fileDefs.get(m[1]) || cvarDefsGlobal.get(m[1]);
      if (name) cvars.add(name);
    }

    const regArrRe = /\bCvar_RegisterVariable\s*\(\s*&([A-Za-z_][A-Za-z0-9_]*)\s*\[[^\]]+\]\s*\)/g;
    while ((m = regArrRe.exec(clean))) {
      const list = cvarArrays.get(m[1]);
      if (list) for (const name of list) cvars.add(name);
    }

    const regAliasRe = /\bCvar_RegisterAlias\s*\([^,]+,\s*"([^"]+)"\s*\)/g;
    while ((m = regAliasRe.exec(clean))) {
      cvars.add(m[1]);
    }

    const cmdRe = /\bCmd_AddCommand(?:_ClientCommandQC|_ClientCommand|_Console)?\s*\(\s*"([^"]+)"/g;
    while ((m = cmdRe.exec(clean))) {
      if (!m[1].startsWith("__")) cmds.add(m[1]);
    }

    const cmd2Re = /\bCmd_AddCommand2\s*\(\s*"([^"]+)"\s*,[^,]+,\s*src_(?:command|client)\b/g;
    while ((m = cmd2Re.exec(clean))) {
      if (!m[1].startsWith("__")) cmds.add(m[1]);
    }

    const cmdArrRe = /\bCmd_AddCommand\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\[[^\]]+\]\s*,/g;
    while ((m = cmdArrRe.exec(clean))) {
      const list = stringArrays.get(m[1]);
      if (list) for (const name of list) if (!name.startsWith("__")) cmds.add(name);
    }

    const cmdStructRe = /\bCmd_AddCommand\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\[[^\]]+\]\.name\s*,/g;
    while ((m = cmdStructRe.exec(clean))) {
      const list = structNameArrays.get(m[1]);
      if (list) for (const name of list) if (!name.startsWith("__")) cmds.add(name);
    }
  }

  return { cvars, cmds };
}

function collectWorkingTreeSources(repoRoot) {
  const quakeDir = path.join(repoRoot, "Quake");
  const sources = new Map();
  function walk(dir, relPrefix) {
    for (const ent of fs.readdirSync(dir, { withFileTypes: true })) {
      const full = path.join(dir, ent.name);
      const rel = relPrefix ? `${relPrefix}/${ent.name}` : ent.name;
      if (ent.isDirectory()) {
        walk(full, rel);
      } else if (ent.isFile() && ent.name.endsWith(".c")) {
        sources.set(`Quake/${rel}`, fs.readFileSync(full, "utf8"));
      }
    }
  }
  walk(quakeDir, "");
  return sources;
}

function git(repoRoot, args, options = {}) {
  return execFileSync("git", args, {
    cwd: repoRoot,
    encoding: "utf8",
    maxBuffer: 128 * 1024 * 1024,
    stdio: ["ignore", "pipe", "pipe"],
    ...options,
  });
}

function gitTry(repoRoot, args) {
  try {
    return git(repoRoot, args).trim();
  } catch {
    return null;
  }
}

function collectTreeSourcesAtRef(repoRoot, ref) {
  const treeList = git(repoRoot, ["ls-tree", "-r", "--name-only", ref, "--", "Quake"]).trim();
  if (!treeList) return new Map();
  const cFiles = treeList.split(/\r?\n/).filter(f => f.endsWith(".c"));
  const sources = new Map();
  const batchInput = cFiles.map(f => `${ref}:${f}`).join("\n") + "\n";
  const raw = execFileSync("git", ["cat-file", "--batch"], {
    cwd: repoRoot,
    input: batchInput,
    maxBuffer: 128 * 1024 * 1024,
  });
  let offset = 0;
  for (const file of cFiles) {
    const nl = raw.indexOf(10, offset);
    if (nl < 0) break;
    const header = raw.subarray(offset, nl).toString("utf8");
    offset = nl + 1;
    const parts = header.split(" ");
    if (parts[1] === "missing") continue;
    const size = Number(parts[2]);
    const content = raw.subarray(offset, offset + size).toString("utf8");
    offset += size + 1;
    sources.set(file, content);
  }
  return sources;
}

function readQuakedefVersion(repoRoot) {
  const headerPath = path.join(repoRoot, "Quake", "quakedef.h");
  if (!fs.existsSync(headerPath)) return null;
  const text = fs.readFileSync(headerPath, "utf8");
  const maj = /#define\s+QSSM_VER_MAJOR\s+(\d+)/.exec(text);
  const min = /#define\s+QSSM_VER_MINOR\s+(\d+)/.exec(text);
  const pat = /#define\s+QSSM_VER_PATCH\s+(\d+)/.exec(text);
  if (!maj || !min || !pat) return null;
  return `${maj[1]}.${min[1]}.${pat[1]}`;
}

// Stream git log with -m --topo-order --reverse so:
// - every parent commit is visited strictly before any merge commit, AND
// - symbols created inside merge-conflict resolutions (e.g. r_lightmap_format)
//   are still found.
function streamGitLogFirstSeen(repoRoot, ref, targetCvars, targetCmds) {
  return new Promise((resolve, reject) => {
    const cvarHits = new Map(); // name -> { hash, authorDate, commitDate, author }
    const cmdHits = new Map();
    const remainingCvars = new Set(targetCvars);
    const remainingCmds = new Set(targetCmds);

    const child = spawn(
      "git",
      [
        "log",
        "--no-textconv",
        "-m",
        "--topo-order",
        "--reverse",
        "--format=\x01%H\t%as\t%cs\t%an",
        "-p",
        "-U0",
        ref,
        "--",
        "Quake/*.c",
        "quakespasm/Quake/*.c",
      ],
      { cwd: repoRoot, stdio: ["ignore", "pipe", "pipe"] }
    );

    let stderr = "";
    child.stderr.on("data", chunk => { stderr += chunk.toString("utf8"); });

    let currentCommit = null;
    let buf = "";
    let prevAdded = "";

    const recordCvar = (name) => {
      if (remainingCvars.has(name)) {
        remainingCvars.delete(name);
        cvarHits.set(name, currentCommit);
      }
    };
    const recordCmd = (name) => {
      if (remainingCmds.has(name)) {
        remainingCmds.delete(name);
        cmdHits.set(name, currentCommit);
      }
    };

    const singleCvarRe = /\bcvar_t\b[^=]*=\s*\{\s*"([^"]+)"/g;
    const netMasterRe = /\{\s*"(net_master[A-Za-z0-9_]*)"\s*,/g;
    const aliasRe = /\bCvar_RegisterAlias\s*\([^,]+,\s*"([^"]+)"/g;
    const cmdCallRe = /\bCmd_AddCommand(?:_ClientCommandQC|_ClientCommand|_Console|2)?\s*\(\s*"([^"]+)"/g;
    const menuCmdRe = /\{\s*"(menu_[A-Za-z0-9_]+)"\s*,/g;
    const randCmdRe = /"(say_rand\d)"/g;

    function processLine(line) {
      if (line.startsWith("\x01")) {
        const [hash, authorDate, commitDate, author] = line.slice(1).split("\t");
        currentCommit = { hash, authorDate, commitDate, author };
        prevAdded = "";
        return;
      }
      if (!currentCommit || !line.startsWith("+") || line.startsWith("+++")) {
        prevAdded = "";
        return;
      }
      const code = line.slice(1);
      if (code.includes('"')) {
        let m;
        if (remainingCvars.size > 0) {
          singleCvarRe.lastIndex = 0;
          while ((m = singleCvarRe.exec(code))) recordCvar(m[1]);
          if (/\bcvar_t\b/.test(prevAdded)) {
            const combined = prevAdded + " " + code;
            singleCvarRe.lastIndex = 0;
            while ((m = singleCvarRe.exec(combined))) recordCvar(m[1]);
          }
          if (code.includes("net_master")) {
            netMasterRe.lastIndex = 0;
            while ((m = netMasterRe.exec(code))) recordCvar(m[1]);
          }
          if (code.includes("Cvar_RegisterAlias")) {
            aliasRe.lastIndex = 0;
            while ((m = aliasRe.exec(code))) recordCvar(m[1]);
          }
        }
        if (remainingCmds.size > 0) {
          if (code.includes("Cmd_AddCommand")) {
            cmdCallRe.lastIndex = 0;
            while ((m = cmdCallRe.exec(code))) {
              if (!code.includes("Cmd_AddCommand_ServerCommand")) recordCmd(m[1]);
            }
          }
          if (code.includes('"menu_')) {
            menuCmdRe.lastIndex = 0;
            while ((m = menuCmdRe.exec(code))) recordCmd(m[1]);
          }
          if (code.includes('"say_rand')) {
            randCmdRe.lastIndex = 0;
            while ((m = randCmdRe.exec(code))) recordCmd(m[1]);
          }
        }
      }
      prevAdded = code;
    }

    child.stdout.on("data", chunk => {
      buf += chunk.toString("utf8");
      let nl;
      while ((nl = buf.indexOf("\n")) >= 0) {
        processLine(buf.slice(0, nl));
        buf = buf.slice(nl + 1);
      }
    });
    child.stdout.on("end", () => {
      if (buf) processLine(buf);
    });
    child.on("error", reject);
    child.on("close", code => {
      if (code !== 0) return reject(new Error(`git log failed on ${ref}: ${stderr.trim()}`));
      resolve({ cvarHits, cmdHits, remainingCvars, remainingCmds });
    });
  });
}

function fallbackPickaxe(repoRoot, ref, name) {
  const out = gitTry(repoRoot, [
    "log",
    "--no-textconv",
    "-m",
    "--topo-order",
    "--reverse",
    "--format=%H\t%as\t%cs\t%an",
    "-S",
    `"${name}"`,
    ref,
    "--",
    "Quake/*.c",
    "quakespasm/Quake/*.c",
  ]);
  if (!out) return null;
  const firstLine = out.split(/\r?\n/)[0];
  if (!firstLine) return null;
  const [hash, authorDate, commitDate, author] = firstLine.split("\t");
  return { hash, authorDate, commitDate, author };
}

function computeDigest(releases, entries) {
  const h = crypto.createHash("sha256");
  for (const r of releases) h.update(`R\0${r.version}\0${r.date}\n`);
  for (const e of entries) {
    h.update(`E\0${e.name}\0${e.kind}\0${e.date || ""}\0${e.engine}\0${e.version || ""}\n`);
  }
  return h.digest("hex");
}

function render(releases, entries, previous, nowSec = Math.floor(Date.now() / 1000)) {
  const digest = computeDigest(releases, entries);
  const generated_at = previous && previous.digest === digest ? previous.generated_at : nowSec;
  return { schema: SCHEMA, generated_at, digest, releases, entries };
}

function serialize(doc) {
  return JSON.stringify(doc, null, 1) + "\n";
}

function validate(doc, sourceSymbols = null, opts = {}) {
  if (!doc || typeof doc !== "object") throw new Error("Root must be a JSON object");
  if (doc.schema !== SCHEMA) throw new Error(`Expected schema ${SCHEMA}, got ${doc.schema}`);
  if (!Number.isInteger(doc.generated_at) || doc.generated_at <= 0)
    throw new Error("generated_at must be a positive integer");
  if (!Array.isArray(doc.releases)) throw new Error("releases must be an array");

  let prevVer = null;
  for (const r of doc.releases) {
    if (!r || typeof r !== "object") throw new Error("Release entry must be an object");
    if (typeof r.version !== "string" || !VERSION_RE.test(r.version))
      throw new Error(`Invalid release version "${r.version}"`);
    if (typeof r.date !== "string" || !DATE_RE.test(r.date))
      throw new Error(`Invalid release date "${r.date}"`);
    if (prevVer && compareSemver(prevVer, r.version) >= 0)
      throw new Error(`releases unsorted or duplicate at "${r.version}"`);
    prevVer = r.version;
  }

  if (!Array.isArray(doc.entries) || doc.entries.length < 100)
    throw new Error(`Expected at least 100 entries, got ${doc.entries?.length ?? 0}`);

  let prevKey = null;
  const seenCvars = new Set();
  const seenCmds = new Set();
  let unreleasedCount = 0;

  for (const e of doc.entries) {
    if (!e || typeof e !== "object") throw new Error("Entry must be an object");
    if (typeof e.name !== "string" || !NAME_RE.test(e.name))
      throw new Error(`Invalid entry name "${e.name}"`);
    if (!KINDS.includes(e.kind))
      throw new Error(`${e.name}: invalid kind "${e.kind}"`);
    if (!ENGINES.includes(e.engine))
      throw new Error(`${e.name}: invalid engine "${e.engine}"`);
    if (e.date !== undefined) {
      if (typeof e.date !== "string" || !DATE_RE.test(e.date))
        throw new Error(`${e.name}: invalid date "${e.date}"`);
    }
    if (e.version !== undefined) {
      if (typeof e.version !== "string" || (e.version !== "unreleased" && !VERSION_RE.test(e.version)))
        throw new Error(`${e.name}: invalid version "${e.version}"`);
      if (e.version === "unreleased") unreleasedCount++;
    }
    if (prevKey !== null) {
      const cmpName = compareNames(prevKey.name, e.name);
      const cmp = cmpName !== 0 ? cmpName : (prevKey.kind < e.kind ? -1 : prevKey.kind > e.kind ? 1 : 0);
      if (cmp >= 0)
        throw new Error(`entries unsorted or duplicate at "${e.name}" (${e.kind})`);
    }
    prevKey = { name: e.name, kind: e.kind };
    if (e.kind === "cvar") seenCvars.add(e.name.toLowerCase());
    else seenCmds.add(e.name.toLowerCase());
  }

  const expectedDigest = computeDigest(doc.releases, doc.entries);
  if (doc.digest !== expectedDigest)
    throw new Error("Digest mismatch (regenerate with node .github/scripts/cvar-history.js)");

  if (unreleasedCount > 0) {
    if (opts.releaseTag) {
      throw new Error(
        `Tagged release "${opts.releaseTag}" cannot ship with ${unreleasedCount} "unreleased" entries in history.json. Run: node .github/scripts/cvar-history.js && bash Misc/qssm_pak/build.sh`
      );
    }
    const latestRelease = doc.releases.length ? doc.releases[doc.releases.length - 1].version : null;
    if (opts.quakedefVersion && (!latestRelease || compareSemver(opts.quakedefVersion, latestRelease) > 0)) {
      throw new Error(
        `Quake/quakedef.h is at ${opts.quakedefVersion} (newer than latest recorded release ${latestRelease || "none"}), but history.json still has ${unreleasedCount} "unreleased" entries. Run: node .github/scripts/cvar-history.js && bash Misc/qssm_pak/build.sh`
      );
    }
  }

  if (sourceSymbols) {
    const missingCvars = [...sourceSymbols.cvars].filter(n => !seenCvars.has(n.toLowerCase())).sort(compareNames);
    const missingCmds = [...sourceSymbols.cmds].filter(n => !seenCmds.has(n.toLowerCase())).sort(compareNames);
    if (missingCvars.length || missingCmds.length) {
      const parts = [];
      if (missingCvars.length) parts.push(`missing cvars (${missingCvars.length}): ${missingCvars.join(", ")}`);
      if (missingCmds.length) parts.push(`missing commands (${missingCmds.length}): ${missingCmds.join(", ")}`);
      throw new Error(`history.json is out of date — ${parts.join("; ")}. Run: node .github/scripts/cvar-history.js && bash Misc/qssm_pak/build.sh`);
    }
  }
}

async function buildHistory(repoRoot) {
  const workSources = collectWorkingTreeSources(repoRoot);
  const current = extractFromSources(workSources);
  const committed = extractFromSources(collectTreeSourcesAtRef(repoRoot, "HEAD"));

  // 1. Identify root commit (2010-02-15 FitzQuake 0.85 import).
  const rootCommit = git(repoRoot, ["rev-list", "--max-parents=0", "HEAD"]).trim().split(/\r?\n/)[0];
  const baseline = extractFromSources(collectTreeSourcesAtRef(repoRoot, rootCommit));

  // 2. Discover QSS-M release tags (>= 1.0.0) reachable from HEAD.
  const tagLines = git(repoRoot, [
    "tag", "--merged", "HEAD", "--format=%(refname:short)\t%(creatordate:short)",
  ]).trim().split(/\r?\n/).filter(Boolean);
  const releases = [];
  for (const line of tagLines) {
    const [ver, date] = line.split("\t");
    const m = VERSION_RE.exec(ver);
    if (m && Number(m[1]) >= 1) releases.push({ version: ver, date });
  }
  releases.sort((a, b) => compareSemver(a.version, b.version));

  const quakedefVer = readQuakedefVersion(repoRoot);
  const latestTag = releases.length ? releases[releases.length - 1].version : null;
  const postLatestVersion =
    quakedefVer && (!latestTag || compareSemver(quakedefVer, latestTag) > 0)
      ? quakedefVer
      : "unreleased";

  // 3. Build commit ancestry sets for accurate engine attribution.
  // Include both the local `upstream/qsrebase` ref AND any later upstream QSS
  // merges recorded in HEAD (e.g. `timbergeron | upstream` merging Shpoike's
  // 2026-02-15 QuakeSpasm 0.96.x merges).
  const upstreamTips = [];
  const upstreamQsrebase = gitTry(repoRoot, ["rev-parse", "--verify", "upstream/qsrebase"]);
  if (upstreamQsrebase) upstreamTips.push(upstreamQsrebase);

  const upstreamMergeLines = gitTry(repoRoot, [
    "log",
    "--merges",
    "--format=%P\t%s",
    "HEAD",
  ]);
  if (upstreamMergeLines) {
    for (const line of upstreamMergeLines.split(/\r?\n/)) {
      const tab = line.indexOf("\t");
      if (tab < 0) continue;
      const parents = line.slice(0, tab).trim().split(/\s+/);
      const subject = line.slice(tab + 1);
      if (parents.length >= 2 &&
          (/\bupstream\b|Shpoike\/Quakespasm/i.test(subject) ||
           /^Merge tag 'quakespasm-/i.test(subject) ||
           /^Merge remote-tracking branch 'sf\/master'/i.test(subject))) {
        upstreamTips.push(parents[1]);
      }
    }
  }

  const upstreamSet = new Set();
  const qsCommitSet = new Set();
  if (upstreamTips.length) {
    const revOut = gitTry(repoRoot, ["rev-list", ...upstreamTips]);
    if (revOut) {
      for (const h of revOut.split(/\r?\n/)) if (h) upstreamSet.add(h);
    }

    // Pure QuakeSpasm history before the squashed QSS-R7 import.
    const r7Out = gitTry(repoRoot, [
      "log", "--grep", QSS_R7_MARKER, "--format=%H", "-n", "1", "HEAD",
    ]);
    if (r7Out) {
      const r7Commit = r7Out.split(/\r?\n/)[0];
      const r7Parent = gitTry(repoRoot, ["rev-parse", `${r7Commit}^`]);
      if (r7Parent) {
        const preR7 = gitTry(repoRoot, ["rev-list", r7Parent]);
        if (preR7) for (const h of preR7.split(/\r?\n/)) if (h) qsCommitSet.add(h);
      }
    }

    // Commits brought into QSS via QuakeSpasm `sf/master` or `quakespasm-*` merges.
    const sfMerges = gitTry(repoRoot, [
      "log", "--merges", "--grep=sf/master\\|quakespasm-", "--format=%P", ...upstreamTips,
    ]);
    if (sfMerges) {
      for (const line of sfMerges.split(/\r?\n/)) {
        const parents = line.trim().split(/\s+/);
        if (parents.length >= 2) {
          const commits = gitTry(repoRoot, ["rev-list", parents[1], `^${parents[0]}`]);
          if (commits) {
            for (const h of commits.split(/\r?\n/)) if (h) qsCommitSet.add(h);
          }
        }
      }
    }
  }

  // 4. Extract symbols at pre-QSS-M fork point and each release tag.
  let preQssm = { cvars: new Set(), cmds: new Set() };
  if (upstreamQsrebase) {
    const firstQssm = gitTry(repoRoot, ["rev-list", "--reverse", "upstream/qsrebase..HEAD"]);
    if (firstQssm) {
      const firstHash = firstQssm.split(/\r?\n/)[0];
      const forkParent = gitTry(repoRoot, ["rev-parse", `${firstHash}^`]);
      if (forkParent) {
        preQssm = extractFromSources(collectTreeSourcesAtRef(repoRoot, forkParent));
      }
    }
  }
  const tagSnapshots = releases.map(r => ({
    version: r.version,
    symbols: extractFromSources(collectTreeSourcesAtRef(repoRoot, r.version)),
  }));

  function releaseVersionFor(name, kind) {
    const setKey = kind === "cvar" ? "cvars" : "cmds";
    if (preQssm[setKey].has(name)) return undefined;
    for (const snap of tagSnapshots) {
      if (snap.symbols[setKey].has(name)) return snap.version;
    }
    return postLatestVersion;
  }

  function classifyHeadCommit(hash) {
    if (hash === rootCommit) return "Quake/FitzQuake";
    if (qsCommitSet.has(hash)) return "QuakeSpasm";
    if (upstreamSet.has(hash)) return "QSS";
    return "QSS-M";
  }

  // 5. Find earliest commits for all non-baseline symbols on HEAD.
  const nonBaselineCvars = new Set([...current.cvars].filter(n => !baseline.cvars.has(n)));
  const nonBaselineCmds = new Set([...current.cmds].filter(n => !baseline.cmds.has(n)));

  const headScan = await streamGitLogFirstSeen(repoRoot, "HEAD", nonBaselineCvars, nonBaselineCmds);

  for (const name of headScan.remainingCvars) {
    if (!committed.cvars.has(name)) continue;
    const hit = fallbackPickaxe(repoRoot, "HEAD", name);
    if (hit) headScan.cvarHits.set(name, hit);
  }
  for (const name of headScan.remainingCmds) {
    if (!committed.cmds.has(name)) continue;
    const hit = fallbackPickaxe(repoRoot, "HEAD", name);
    if (hit) headScan.cmdHits.set(name, hit);
  }

  // 6. Scan upstream/spiked (unsquashed QSS R1..R5 history) and upstream/master if present.
  const extraRefs = ["upstream/spiked", "upstream/master"].filter(r =>
    Boolean(gitTry(repoRoot, ["rev-parse", "--verify", r]))
  );
  const extraScans = [];
  for (const ref of extraRefs) {
    const candidatesCvars = new Set();
    const candidatesCmds = new Set();
    for (const [name, hit] of headScan.cvarHits.entries()) {
      const eng = classifyHeadCommit(hit.hash);
      if (eng === "QSS" || eng === "QuakeSpasm") candidatesCvars.add(name);
    }
    for (const [name, hit] of headScan.cmdHits.entries()) {
      const eng = classifyHeadCommit(hit.hash);
      if (eng === "QSS" || eng === "QuakeSpasm") candidatesCmds.add(name);
    }
    if (candidatesCvars.size || candidatesCmds.size) {
      const scan = await streamGitLogFirstSeen(repoRoot, ref, candidatesCvars, candidatesCmds);
      for (const name of scan.remainingCvars) {
        const hit = fallbackPickaxe(repoRoot, ref, name);
        if (hit) scan.cvarHits.set(name, hit);
      }
      for (const name of scan.remainingCmds) {
        const hit = fallbackPickaxe(repoRoot, ref, name);
        if (hit) scan.cmdHits.set(name, hit);
      }
      extraScans.push({ ref, scan });
    }
  }

  const today = localToday();
  const missingCommitted = [];
  const uncommitted = [];

  function buildEntry(name, kind) {
    const setKey = kind === "cvar" ? "cvars" : "cmds";
    if (baseline[setKey].has(name)) {
      return { name, kind, engine: "Quake/FitzQuake" };
    }

    const headHit = kind === "cvar" ? headScan.cvarHits.get(name) : headScan.cmdHits.get(name);
    if (!headHit) {
      if (committed[setKey].has(name)) {
        missingCommitted.push(`${kind}:${name}`);
        return null;
      }
      // Brand-new uncommitted symbol in the working tree.
      uncommitted.push(`${kind}:${name}`);
      const entry = { name, kind, date: today, engine: "QSS-M" };
      const ver = releaseVersionFor(name, kind);
      if (ver) entry.version = ver;
      return entry;
    }

    const engine = classifyHeadCommit(headHit.hash);
    if (engine === "Quake/FitzQuake") {
      return { name, kind, engine };
    }

    // For QSS-M commits, use committer date (when the feature arrived in QSS-M,
    // not an earlier author date from a ported/cherry-picked patch).
    // For upstream QSS/QuakeSpasm commits, keep author date so rebased upstream
    // history preserves original upstream dates.
    let date = engine === "QSS-M" ? headHit.commitDate : headHit.authorDate;

    if (engine === "QSS" || engine === "QuakeSpasm") {
      for (const { scan } of extraScans) {
        const extraHit = kind === "cvar" ? scan.cvarHits.get(name) : scan.cmdHits.get(name);
        if (extraHit && extraHit.authorDate < date && extraHit.authorDate > "2010-02-15") {
          date = extraHit.authorDate;
        }
      }
    }

    const entry = { name, kind, date, engine };
    const ver = releaseVersionFor(name, kind);
    if (ver) entry.version = ver;
    return entry;
  }

  const entries = [];
  for (const name of current.cvars) {
    const e = buildEntry(name, "cvar");
    if (e) entries.push(e);
  }
  for (const name of current.cmds) {
    const e = buildEntry(name, "cmd");
    if (e) entries.push(e);
  }

  if (missingCommitted.length) {
    throw new Error(
      `Failed to find introduction commit in Git history for ${missingCommitted.length} committed symbol(s): ${missingCommitted.sort().join(", ")}`
    );
  }
  if (uncommitted.length) {
    console.warn(`Note: stamped uncommitted working-tree symbol(s) with local date ${today}: ${uncommitted.sort().join(", ")}`);
  }

  entries.sort((a, b) => {
    const cmp = compareNames(a.name, b.name);
    if (cmp !== 0) return cmp;
    return a.kind < b.kind ? -1 : a.kind > b.kind ? 1 : 0;
  });

  return { releases, entries, current };
}

function parseArgs(argv) {
  const opts = {
    output: OUTPUT_PATH,
    validate: false,
    check: false,
    repo: process.cwd(),
    releaseTag: process.env.GITHUB_REF_TYPE === "tag" ? (process.env.GITHUB_REF_NAME || "") : "",
  };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--validate") opts.validate = true;
    else if (a === "--check") opts.check = true;
    else if (a === "--output" && argv[i + 1]) opts.output = argv[++i];
    else if (a === "--repo" && argv[i + 1]) opts.repo = argv[++i];
    else if (a === "--release-tag" && argv[i + 1]) opts.releaseTag = argv[++i];
    else if (a === "--help" || a === "-h") {
      console.log("Usage: node .github/scripts/cvar-history.js [--validate|--check] [--release-tag tag] [--output path] [--repo path]");
      process.exit(0);
    } else {
      throw new Error(`Unknown argument: ${a}`);
    }
  }
  return opts;
}

async function main(argv = process.argv.slice(2)) {
  const opts = parseArgs(argv);
  const outPath = path.isAbsolute(opts.output) ? opts.output : path.join(opts.repo, opts.output);
  const quakedefVersion = readQuakedefVersion(opts.repo);

  if (opts.validate) {
    const doc = JSON.parse(fs.readFileSync(outPath, "utf8"));
    const sourceSymbols = extractFromSources(collectWorkingTreeSources(opts.repo));
    validate(doc, sourceSymbols, { quakedefVersion, releaseTag: opts.releaseTag });
    console.log(`Validated ${doc.entries.length} entries across ${doc.releases.length} releases in ${opts.output}`);
    return;
  }

  let previous = null;
  if (fs.existsSync(outPath)) {
    try { previous = JSON.parse(fs.readFileSync(outPath, "utf8")); } catch {}
  }

  const { releases, entries, current } = await buildHistory(opts.repo);
  const doc = render(releases, entries, previous);
  validate(doc, current, { quakedefVersion, releaseTag: opts.releaseTag });
  const json = serialize(doc);

  if (opts.check) {
    const existing = fs.existsSync(outPath) ? fs.readFileSync(outPath, "utf8") : "";
    if (existing !== json) {
      console.error(`${opts.output} differs from generated history.`);
      process.exitCode = 3;
      return;
    }
    console.log(`${opts.output} is up to date (${entries.length} entries).`);
    return;
  }

  fs.mkdirSync(path.dirname(outPath), { recursive: true });
  const existing = fs.existsSync(outPath) ? fs.readFileSync(outPath, "utf8") : null;
  if (existing !== json) {
    fs.writeFileSync(outPath, json, "utf8");
    console.log(`Wrote ${entries.length} entries to ${opts.output}`);
  } else {
    console.log(`${opts.output} unchanged (${entries.length} entries).`);
  }
}

module.exports = {
  SCHEMA,
  ENGINES,
  KINDS,
  localToday,
  compareNames,
  compareSemver,
  stripCCommentsAndDeadIf0,
  extractFromSources,
  computeDigest,
  render,
  serialize,
  validate,
  buildHistory,
  main,
};

if (require.main === module) {
  main().catch(err => {
    console.error(err.message || err);
    process.exit(1);
  });
}
