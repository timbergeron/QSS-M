Cvar and command descriptions
=============================

The "All" tab of the QSS-M cvar sheet is the source of truth for the text the
engine shows about cvars and commands:

- the footer tooltip under the selected row of the options menus (Short Description)
- the line printed under a bare cvar query such as `fov` (Short Description)
- `describe <name>` (Description, falling back to Short Description)
- `apropos` / `find`, which also match description text
- Ctrl/Cmd-K menu search, which ranks description matches below names and keywords

The engine never reads the sheet. It reads `misc/descriptions.json` from
`qssm.pak`, so the text works offline and changes only when a new package is
installed.

**Updating**

Edit the sheet, then run:

```sh
node .github/scripts/descriptions.js
node .github/scripts/descriptions.js --validate
bash Misc/qssm_pak/build.sh
```

The exporter selects columns by header name, so reordering or adding columns is
safe; renaming "Console Variables", "Type", "Engine", "Short Description" or
"Description" is not. It:

- keeps rows typed Variable, Command or Startup (chat macros, keys and shortcuts
  are not lookups) and splits paired names such as `-back, +back`
- drops the default value from the name cell (`fov "90"` becomes `fov`)
- folds curly quotes, dashes and non-breaking spaces to ASCII, and fails on any
  other non-ASCII character so it can be added to `CHAR_MAP` deliberately
- resolves duplicate names: a row naming one thing beats a shared
  `-x, +x` row, then by engine (QSS-M, QSS, Quakespasm, Fitzquake, Quake 1.09),
  then by type (Variable, Command, Startup), and lists them
- lists `+`/`-` pairs that still share one text, since a shared row's wording
  usually fits only one half ("Stops moving backward." on `+back`)
- leaves the file untouched, including `generated_at`, when the content digest
  is unchanged

`--check` exits 3 when the sheet differs from the bundled file without writing
it. CI runs the unit tests and `--validate` offline; it never fetches the sheet.

**Menu tooltips**

The caption sits one blank line under the lowest text the menu drew that frame
(`draw_menu_text_bottom`, tracked by the menu-canvas character drawers in
`gl_draw.c`), so short menus get it right under their rows and tall ones push
it down. It is drawn only when the whole description fits between there and the
bottom of the window; a cramped window shows nothing rather than half a
sentence. It hides while an inline menu search or the Ctrl/Cmd-K palette is
open, during live previews, on Display rows that show their own live footer,
and for rows listed in `menu_tooltip_skip` in `menu.c` (self-explanatory
settings such as volume). `menu_tooltips 0`, or Misc > Menu Tooltips, turns
them off.

Two-line and three-line captions are balanced: the fewest lines that fit, split
to near-equal widths so no word is left on its own. A menu's own short hint
("+shift for RGB colors", "strength 0 = disabled") goes through
`M_SetMenuHint` and is drawn in the same slot under the caption, so the caption
never jumps when a hint comes and goes. Menus that reserve their own hint row
(list menus, the color picker) draw it with `M_PrintHint`, in the same style.
Skywind's four sliders share one
`r_skywind` cvar, so their captions live in `menu_tooltip_skywind` in `menu.c`
rather than in the sheet.

**Later: runtime refresh**

`generated_at` and `digest` exist so a background refresh can be added without
a format change: fetch a hosted copy with `If-None-Match`, keep it in
`id1/backups/`, and load whichever of the cached and packaged copies has the
newer `generated_at`.
