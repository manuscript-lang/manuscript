+++
title = "Patterns and URLs"
weight = 8
+++

# Patterns and URLs

Pull fields out of text with a regular expression, and take a URL apart.

## Count lines by a field

Save as `levels.ms`. `compile` returns an error for a bad pattern, so a typo shows up at startup. `capture_named` returns the named groups of the first match, or an empty map when the line does not match, which makes skipping a bad line one check.

A value read from the map is borrowed from it, so `.clone()` it before using it as a key in `counts`.

<!-- manuscript-example: {"mode":"run","stdout":"INFO: 2\nWARN: 1\n"} -->
```manuscript
import compile from "@std/regex.ms"

fn main() Void! {
    line := compile("(?P<level>[A-Z]+) (?P<path>/\\S*) (?P<ms>[0-9]+)ms")?
    log := ["INFO /home 12ms", "WARN /search 340ms", "INFO /home 9ms", "not a log line"]
    var counts = Map[String, Int]()

    for entry in log {
        found := line.capture_named(entry)
        if found.is_empty() { continue }

        level := found["level"].clone()
        seen := counts.get_or(level, 0)
        counts[level] = seen + 1
    }

    for level in counts.keys().sorted() {
        print(f"{level}: {counts[level]}")
    }
}
```

- `matches` tests, `find_all` lists every match, `capture` returns `[whole, group1, ...]` by position, and `capture_all` does that for every match.
- `replace_all(text, replacement, null)` writes the replacement literally: `$1` is not expanded. The last argument bounds the output size when the input is untrusted.
- Matching is linear in the input, so a hostile pattern or text cannot hang the program.

## Take a URL apart

Save as `link.ms`. `parse_url(text)?` turns text into a `Url` and fails for anything that is not an absolute URL. Its fields are the parts: `scheme`, `host`, `port`, `path`, `query` and `fragment`. `query_entries()` decodes the query, `with_query` swaps it, `resolve` joins a relative link and `format` writes the `Url` back to text.

<!-- manuscript-example: {"mode":"run","stdout":"example.com 8443 /search top\nq=a b\npage=2\nhttps://example.com:8443/search?q=x+y#top\nhttps://example.com:8443/next\na%20b%26c\n"} -->
```manuscript
import QueryEntry, encode_component, parse_url from "@std/net/url.ms"

fn main() Void! {
    link := parse_url("https://example.com:8443/search?q=a%20b&page=2#top")?
    print(f"{link.host} {link.port or 443} {link.path} {link.fragment}")
    for entry in link.query_entries()? {
        print(f"{entry.key}={entry.value}")
    }
    print(link.with_query([QueryEntry("q", "x y")]).format()?)
    print(link.resolve("/next")?.format()?)
    print(encode_component("a b&c"))
}
```

- `port` is `null` when the URL names none, so `or` supplies the scheme's default.
- `path` stays escaped and `fragment` is decoded; `decode_component` and `encode_component` convert one piece.
- For the module API, run `ms search url`.
