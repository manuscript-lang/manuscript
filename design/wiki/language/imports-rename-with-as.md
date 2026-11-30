[Wiki](../index.md) › [Language](index.md)

# Imports rename with `as`

Decision (Chinmay, 2026-11-30): `import parse as parse_toml from "@std/data/toml.ms"` binds an export under another name, because several modules export the same name (`parse` in csv and toml). It works in bare, parenthesized and grouped imports, and replaces the earlier rule that a clash needed a wrapper module.

`MsImport` keeps both names: `name`/`name_pos` is the export in the target module, `local`/`local_pos` is what this module sees (equal when there is no `as`). Look up exports with `name`; bind, collide, report unused and place editor occurrences with `local`. The formatter keeps `x as y` as one binding, and the import fixes (`import_fix.c`, `lint_imports.c`) delete the whole `x as y`.

Apply when: touching import parsing, resolution, lint fixes, or editor navigation of imports. Tests: `tests/lang/modules/import-rename-clashing-names.ms`, `tests/diagnostics/names/MS2002-import-rename-collides.ms`.
