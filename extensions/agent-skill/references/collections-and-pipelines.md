# Collections and pipelines

Prelude constructors: `[1, 2]`, `{"a": 1}`, `List[Int](reserve: 8)`, `Map[String, Int]()`, `Set[Int]()`. An empty `[]` or `{}` is an error unless the context gives its type (`xs List[Int] := []`, an argument, a return, a field). Mutation requires var; a List is read with `xs[i]`.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
fn main() Int {
    values := [1, 2, 3, 4]
    total := (
        values.filter(x => x > 2).map(x => x * 2).sum()
    )
    var counts = Map[String, Int]()
    counts["total"] = total
    if var n = counts["total"]? {
        n += 1
    }
    if counts.get_or("total", 0) == 15 and values.length() == 4 { return 0 }

    return 1
}
```

`values.length()` counts a List, Map, Set or String; always call it with parentheses. Map `.get(key)` returns nullable; `.get_or(key, default)` supplies a fallback. Iterate `.entries()` and read `.key`/`.value`. List `.slice(start, end)` returns a borrowed Result (an error when `end` is past the length); `xs[i]` reads an element (a negative or too-large index faults; use `xs.last()` for the last element) and `.get_or(index, default)` supplies a fallback. `.take(n)` and `.drop(n)` clamp. `m.keys()`, `m.values()`, `m.get(k)`, `xs.first()`, `xs.last()`, `s.split(sep)` and `s.chars()` borrow their receiver: use them in place or `.clone()` to keep them, and do not change the receiver while one is in use.

List `.filter/.map/.sum` are methods (simple chains fuse into one loop); similarly named stream steps are imported functions. Use `xs.count(f)` for `xs.filter(f).length()`. Both call `f` once per element in order. Replace `not xs.filter(f).is_empty()` with `xs.any(f)` only when `f` is pure and stopping early is safe. If `f` increments a counter, for example, `any` skips those increments after the first match.

Prefer in-place `xs.sort()`, `xs.reverse()`, `xs.retain(f)`, `xs.extend(ys)` over allocating `sorted()` / `reversed()` / `filter()` when you own `xs`. Pre-size collections with `List[T](reserve: n)` and `m.reserve(n)`, and update existing map entries in place with `if var n = m[k]? { n += 1 } else { m[k.clone()] = 1 }` so keys are cloned only on insert.

`String.length()` counts UTF-8 bytes (`"é"` is 2); `scalar_length()` counts characters and `display_width()` (a Result) counts terminal columns, so pad and underline with those. `String.view(a, b)` and `String.view_bytes()` borrow with zero allocation (`slice(a, b)` and `to_bytes()` copy); `for x in s.split(sep)` / `s.lines()` / `s.chars()` step in place with no heap list. Strings grow in place with spare room: build text with `var out = ""; out += piece` instead of collecting into a `List[String]` to `.join("")`. Build byte buffers with `BytesBuilder` from `@std/bytes.ms`. Read a file's text with `ok_or(read_file(path).wait()?.decode_utf8(), Error("not UTF-8"))?`: `read_file` returns a Promise of Bytes, and there is no `read_text`.
