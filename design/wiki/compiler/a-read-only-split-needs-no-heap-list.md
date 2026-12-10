[Wiki](../index.md) › [Compiler and build](index.md)

# A read-only split needs no heap list

`String.split` is declared `hold ... List[&String]`: its pieces view the text, so the copying runtime split made every piece over the inline limit a heap string and every call a heap list (logstats 4x, grep 2.7x slower than C).

- The split emits the view form (`msrt_string_split_view`); the ownership pass binds a split result to the text it came from.
- A split whose list is only read (the value or its one local used only by `list.len`, `list.get` and the drop) uses an eight-piece frame buffer (`msrt_string_split_view_into`), one alloca per op reused each iteration; any other use, including copying a load of that local, keeps the heap list.
- `for x in text.split(sep)` builds no list: `lower_for.c` steps with a byte offset that advances by piece and separator (`at <= len` continues for a non-empty separator, `at < len` for an empty one). Same for `lines()` and `chars()`.
- Not done: splits seen after inlining; `split(..)[0]` as a first-piece call.

Fixtures: [read in place](../../../tests/lang/strings/split-read-in-place-needs-no-heap-list.ms), [for over split](../../../tests/lang/strings/for-over-split-visits-pieces-without-a-list.ms).
