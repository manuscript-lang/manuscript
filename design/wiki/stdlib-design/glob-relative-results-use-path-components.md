[Wiki](../index.md) › [Standard-library design](index.md)

# Glob relative results use path components

Verified: `glob(".", GlobOptions(patterns: ["*.txt"]))` returned no matches for
an existing `a.txt` because the relative-path helper treated `.` as a literal
prefix and turned the result into `../txt` (#3299). Relative parent queries had
the same coordinate mismatch. Byte offsets also dropped the first filename
byte beneath a Windows volume root.

Anchor the query root once with the existing lexical absolute-path helper, then
subtract common path components. Do not resolve filesystem links or count a
root as one separator byte. Keep patterns, excludes, callbacks, and returned
paths in their documented forms; output always uses `/` separators.

Patterns are cleaned of `.` and empty segments (`./a`, `a//b`), with trailing `/` kept as a directories-only flag (links to directories count); relative patterns never match the root entry itself (`.*` lists only dotfiles).

Apply when: changing filesystem glob traversal roots or relative result paths.
Verify: `fs-glob-relative.mn` and `ctest --preset ci` (`relative_paths_keep_whole_components`, `glob_relative_roots_match_the_same_files_as_absolute_roots`, using an isolated child process cwd rather than mutating the test runner's cwd).
