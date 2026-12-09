# Occurrence index in the C tooling layer

## Summary

- Problem: two commands of the C driver are short of the Rust ones because the C checker has no occurrence index (every resolved declaration and use, keyed by identity). `ms diagram --format html` ships an empty type-hint table, and `ms search_symbol` finds standard-library symbols only. The Rust index is `crates/ms-lsp/src/index.rs` (1.5k lines) with `nav.rs` and `query.rs`.
- Change: `src/tooling/occurrence.c` builds the index of the user modules from the checker's facts (types per node, refs per node, call and local tables). Entries carry module, byte range, identity key, declaration and write flags, and type. `ms search` and `ms lsp` use it for declarations (workspace scan), hover text and references.
- Not changed: the Rust crates, the HTML page, and the order of entries (file, offset, identity kind in the old key-prefix order), so entries sort and group as the Rust index does.

## Status

Implemented 2026-11-22; name sites recorded by the front end 2026-12-09 (see Design). The HTML diagram's hint table, part of the first motivation, no longer reads this index; its unused `ms_occurrence_type_hints` is deleted. Direction (coordinator, relaying Chinmay): gaps are not acceptable, every command at parity; reuse a Manuscript index if one exists, otherwise build it. No Manuscript language-server port or index exists in this checkout (`src/ms` is empty, no `.ms` file implements one), so the index is C in the tooling layer, small and data-oriented.

## Problem

`ms diagram --format html` on `tests/commands/diagram/html` gives `"t":[[],[]]`; the recorded Rust page carries 15 types and 70 hint rows. `ms search_symbol Shape` in a project prints no project match.

## Design

One walk per user module over the syntax tree with the module's facts:

1. Declarations: each module symbol, type fields, enum cases, interface operations, methods, imports, parameters, and every binding site (patterns, loop and arm variables, lambda parameters).
2. Uses: names and members with a ref, constructor calls and labels, match arms, assignments.
3. Written type references and type parameters.

Entries are sorted by (file, offset, identity) and de-duplicated, as the Rust index does. `ms_occurrence_at` finds the entry under a byte by binary search.

### Recorded name sites (2026-12-09)

The first version rebuilt positions and scopes the checker had thrown away: it scanned header text for declared names, re-resolved type-parameter scopes, and formatted each identity as a string (`symbol:<file>:<offset>`) that `src/lsp` parsed back. Now the front end records them once:

- The parser keeps where a declared name is written: `MsDecl.name_pos`, the loop variable's `name_pos`, beside the existing `MsMethod.pos` and `MsArmBinding.pos`.
- `MsTypeRefRecord` keeps each written type's name offset, name, and the alias it went through.
- `ms_check_param_variable` stamps a type variable with the module and offset of the parameter that declares it, so a use finds its parameter without a scope walk.
- An identity is an `MsIdentity` struct (kind, file, owner, name, offset), compared with `ms_identity_equal`; names compare as text so the editor's two checked programs agree.
- Module-cache records carry no offset or name. Both index users check with `recover`, which skips the cache.

Measured on 5,924 tracked `.ms` files against the previous build: the index and semantic tokens are identical on all but 6 files, each a case the text scan got wrong (arm payload names on a later line, a receiver's own type parameters, `N` in `Array[Int, N]`, methods on a rejected receiver).

## Alternatives considered

- Do nothing: leaves two commands short of parity, which the owner has ruled out.
- Index the lowering instead of the syntax: lowering has no source positions for names.
- Write it in Manuscript: the C driver cannot run `.ms` tooling yet (`src/ms` is empty), so this waits for that layer; the module is small and its data is flat arrays, so porting later is mechanical.

## Testing

Differential: `ms diagram --format html` against the frozen Rust binary over the conformance projects, comparing the hint table; the recorded `diagram/html` fixture; `ms search_symbol` over projects against the same binary.
