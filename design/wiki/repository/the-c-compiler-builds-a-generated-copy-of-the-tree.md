[Wiki](../index.md) › [Repository maintenance](index.md)

# The C compiler builds a generated copy of the tree

Decision (Chinmay, 2026-12-06): Manuscript sources use the `mn` extension, `mn.toml` manifests, `// mn:` directives and the `mn` command, with no older spelling kept in the repository, because the older extension is already claimed on GitHub by other languages. The C compiler is frozen and reads only the older spelling, so it is the bootstrap seed: `cmake/Stage0Tree.cmake` writes a copy of the tree in the older spelling to `.artifacts/stage0/`, and every C build and C-driven check runs there. `GNUmakefile` wraps `Makefile` (which runs inside the copy) and carries rewritten files back.

- The mapping is exact in both directions over every file, so a recorded fixture or generated page that the C tools rewrite comes back byte for byte in the new spelling. `make stage0-check` proves it; a file that names both spellings fails it, so prose names the old one in words.
- The C world (`src/` except `src/stdlib/`, `cmake/`, `CMakeLists.txt`, `CMakePresets.json`, `Makefile`) is copied unchanged, so no `.c` or `.h` file was edited.
- The first self-hosted stage must read the new spelling, so it is built from a seed copy of `compiler/` (`make seed`) where only what the C compiler reads is changed (file names, import specifiers, directive comments, manifests) and string literals stay as written. A plain copy would build a compiler that still accepts only the older spelling.
- Left on purpose: `.ms-cache`, `.msmod`, `.msversion` and the other cache and version names the C compiler produces, the `MS_*` environment variables, and bench language folders named `ms`.

Apply when: you add a file, run a tool that records or generates files, touch CI, or change what the C compiler reads.
Evidence: `GNUmakefile`, [cmake/Stage0Tree.cmake](../../../cmake/Stage0Tree.cmake), [tools/bootstrap.mn](../../../tools/bootstrap.mn).
Verify: `make stage0-check` passes, `make repo-check` passes, and `make bootstrap` builds ms1 from the seed copy and ms1 checks `compiler/cli/mn.toml`.
