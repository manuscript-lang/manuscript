# `Path` follows Rust `Path` rules

* Status: **Proposed** (2026-12-13, owner chose Rust style over Node style)
* Authors: [chinmaymk](https://github.com/chinmaymk)
* Implementation: the PR that adds this file
* Direction: "keep it rust style" (owner, 2026-12-13)

## Summary

- Problem: `@std/os/path.ms` read paths Node style while the filesystem layer read them Rust style, so one path gave two answers.
- Change: `Path` and the filesystem share one byte core (`internal/path/core.ms`) with Rust `Path` rules.
- Decision requested: approve the visible changes below.

## Motivation

```ms
posix("a").join(["/x"]).text   // before: "a/x"   after: "/x"
posix("a/b/").normalize().text // before: "a/b/"  after: "a/b"
```

Two libraries held the same algorithms: `internal/fs/path.ms` (bytes) and `internal/path/lex.ms` (text, 725 lines). They disagreed on joins, trailing separators and roots.

## Detailed design

One core takes the dialect as a `windows` flag. The filesystem passes the host's flag. `Path` passes its own. `Path` methods decode the core's bytes as UTF-8; the core splits only at ASCII separators, so the text stays valid.

Visible changes (POSIX unless noted):

- `join`: an absolute part replaces what came before. `join("a", "/x")` is `/x`.
- `normalize`, `join`, `dirname`: a trailing separator drops (`a/` is `a`). `dirname("a//b")` is `a`, `dirname("a/./b")` is `a`.
- `basename("/")` is `/`; `basename("")` is `.`.
- `join("", "")` is empty; `normalize("")` is `.`.
- `relative(a, a)` is `.`, not empty.
- `extension`, `stem`: the last element is the name (a trailing `.` element is skipped).
- `with_extension` returns a cleaned path.
- Windows: `\dir` and `C:dir` are not absolute, so `resolve` and `relative` reject them. A `\\srv\\share` path reads an empty share, as Rust does. Three leading separators make a rooted path, not a UNC server. Output keeps native `\` separators. Name comparison in `relative` folds case.
- `to_namespaced_path` only prefixes paths that are absolute under these rules.

HTTP request-path cleaning keeps its trailing slash: `wire.ms` adds it back after `bytes_clean`.

## Alternatives considered

- Keep Node style, convert the filesystem layer: breaks the guards (`remove` target check, ancestor walk, copy-into-self).
- Keep both libraries: two answers for one path.

## Fit with the language

- **Platforms:** Windows rules are covered by the recorded corpus on every host; the all-platform CI run covers the host-only calls.
