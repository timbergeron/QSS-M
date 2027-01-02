"use strict";
const test = require("node:test");
const assert = require("node:assert/strict");
const {
  stripCCommentsAndDeadIf0,
  extractFromSources,
  render,
  validate,
  compareSemver,
} = require("./cvar-history.js");

function bulkEntries(n) {
  const entries = [];
  for (let i = 0; i < n; i++) {
    entries.push({
      name: `cvar_${String(i).padStart(3, "0")}`,
      kind: "cvar",
      date: "2026-12-01",
      engine: "QSS-M",
      version: "unreleased",
    });
  }
  return entries;
}

test("stripCCommentsAndDeadIf0 strips comments and #if 0 blocks but preserves strings", () => {
  const src = `
// cvar_t ignored1 = {"ignored1", "0"};
/* cvar_t ignored2 = {"ignored2", "0"}; */
#if 0
cvar_t dead_var = {"dead_var", "0"};
#endif
cvar_t live_var = {"live_var", "http://example.com"};
`;
  const clean = stripCCommentsAndDeadIf0(src);
  assert.ok(!clean.includes("ignored1"));
  assert.ok(!clean.includes("ignored2"));
  assert.ok(!clean.includes("dead_var"));
  assert.ok(clean.includes('"live_var"'));
  assert.ok(clean.includes("http://example.com"));
});

test("extractFromSources extracts cvars, arrays, aliases, and user commands while skipping server/reserved commands", () => {
  const sources = new Map([
    ["Quake/a.c", `
      static cvar_t cl_foo = {"cl_foo", "1", CVAR_ARCHIVE};
      cvar_t net_masters[] = {
        {"net_master1", ""},
        {"net_master2", ""},
        {NULL}
      };
      char cmd_rand[2][10] = { "say_rand0", "say_rand1" };
      static struct { const char *name; void (*fn)(void); } menucommands[] = {
        {"menu_main", M_Main},
        {"menu_video", M_Video}
      };
      void Init(void) {
        Cvar_RegisterVariable (&cl_foo);
        Cvar_RegisterVariable (&cl_ext, NULL);
        Cvar_RegisterVariable (&net_masters[i]);
        Cvar_RegisterAlias (&cl_foo, "_cl_foo");
        Cmd_AddCommand ("whatsnew", WN_f);
        Cmd_AddCommand_ClientCommand ("status", S_f);
        Cmd_AddCommand_ClientCommandQC ("god", G_f);
        Cmd_AddCommand_Console ("reconnect", R_f);
        Cmd_AddCommand_ServerCommand ("dmg", D_f);
        Cmd_AddCommand ("__startupconfigdone", Done_f);
        Cmd_AddCommand (cmd_rand[i], Rand_f);
        Cmd_AddCommand (menucommands[i].name, menucommands[i].fn);
      }
    `],
    ["Quake/b.c", `
      cvar_t cl_ext = {"cl_ext", "0"};
    `],
  ]);

  const { cvars, cmds } = extractFromSources(sources);
  assert.deepEqual([...cvars].sort(), ["_cl_foo", "cl_ext", "cl_foo", "net_master1", "net_master2"]);
  assert.deepEqual([...cmds].sort(), [
    "god", "menu_main", "menu_video", "reconnect",
    "say_rand0", "say_rand1", "status", "whatsnew",
  ]);
  assert.ok(!cmds.has("dmg"));
  assert.ok(!cmds.has("__startupconfigdone"));
});

test("compareSemver orders major, minor, patch numerically", () => {
  assert.ok(compareSemver("1.4.1", "1.10.0") < 0);
  assert.ok(compareSemver("1.7.0", "1.6.5") > 0);
  assert.equal(compareSemver("1.7.0", "1.7.0"), 0);
});

test("validate rejects tampered digest, bad fields, unsorted entries, and missing source symbols", () => {
  const releases = [
    { version: "1.6.5", date: "2025-06-16" },
    { version: "1.7.0", date: "2026-11-12" },
  ];
  const entries = bulkEntries(105);
  const doc = render(releases, entries, null, 1000);
  validate(doc);

  // Keeping digest preserves generated_at
  assert.equal(render(releases, entries, doc, 2000).generated_at, 1000);

  const clone = () => JSON.parse(JSON.stringify(doc));
  let c = clone(); c.entries[0].engine = "QSS"; assert.throws(() => validate(c), /Digest mismatch/);
  c = clone(); c.entries[0].date = "2026/01/01"; assert.throws(() => validate(c), /invalid date/);
  c = clone(); c.entries[0].kind = "alias"; assert.throws(() => validate(c), /invalid kind/);
  c = clone(); [c.entries[0], c.entries[1]] = [c.entries[1], c.entries[0]]; assert.throws(() => validate(c), /unsorted/);
  c = clone(); c.releases.reverse(); assert.throws(() => validate(c), /unsorted/);

  // Fails when a source symbol is missing from history.json
  assert.throws(
    () => validate(doc, { cvars: new Set(["cvar_000", "new_untracked_cvar"]), cmds: new Set() }),
    /missing cvars \(1\): new_untracked_cvar/
  );
  assert.throws(
    () => validate(doc, { cvars: new Set(["cvar_000"]), cmds: new Set(["new_untracked_cmd"]) }),
    /missing commands \(1\): new_untracked_cmd/
  );

  // Fails at release time if "unreleased" entries remain
  assert.throws(
    () => validate(doc, null, { quakedefVersion: "1.8.0" }),
    /still has 105 "unreleased" entries/
  );
  assert.throws(
    () => validate(doc, null, { releaseTag: "1.8.0" }),
    /Tagged release "1.8.0" cannot ship/
  );
  // Allowed when quakedef.h matches latest release (dev branch after 1.7.0)
  validate(doc, null, { quakedefVersion: "1.7.0" });
});
