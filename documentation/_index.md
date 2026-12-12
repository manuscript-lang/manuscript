+++
title = "Manuscript: Simple, Safe, Fast programming language for agents"
weight = 1
bookToC = false
description = "A compiled language for code written by agents, with effects that show what code can reach. One owner per value with no GC, no lifetimes, no async, and one tool."
+++

{{< docs-home part="hero" >}}

## A taste

An HTTP server and client in 12 lines. Each connection runs as its own promise across cores, and `server.close()` shuts it down cleanly.

<!-- manuscript-example: {"mode":"run","stdout":"hello /orders\n"} -->
```manuscript
import (
    fetch from "@std/net/fetch.ms",
    buffered, text from "@std/net/http.ms",
    serve from "@std/net/net.ms",
)

fn main() Void! {
    handler := buffered(request => text(200, f"hello {request.path}"))
    server := serve("127.0.0.1:0", handler)?
    response := fetch(f"http://{server.address()}/orders").wait()?
    print(response.text()?)
    return server.close()
}
```

## What the compiler catches

<div class="home-taste">

Use-after-move names both lines at compile time:

<!-- manuscript-example: {"mode":"error","contains":"is moved here but used again"} -->
```manuscript
fn main() Void {
    name := "ada"
    var names = List[String]()
    names.append(name)
    print(name)
    // move.ms:4:18: type: `name` is moved here but used again at 5:11
}
```

</div>

### Effects: what can this code reach?

Agents edit code fast, and a small edit can add a file write or a network call. Manuscript makes that visible. A function is pure unless a comment permits what it reaches, and the checker follows every call path.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import read_file, write_file from "@std/os/fs.ms"

// ms: allow_effect std.fs.read
fn summarize(path &String) UInt64! {
    text := read_file(path).wait()?
    return ok(text.length())
}

// ms: allow_effect std.fs.read
fn summarize_and_log(path &String) UInt64! {
    write_file("audit.log", path).wait()?
    return summarize(path)
    // warning MSL116: `summarize_and_log` reaches std.fs.write: summarize_and_log -> write_file
}
```

- Standard-library calls declare effects: `std.fs.read`, `std.net.connect`, `std.process.run`, `std.env.read`, `std.clock.read` and more.
- Your own wrappers declare names with `// ms: effect db.write`, so callers see intent, not internals.
- A dependency cannot exceed the effects its `ms.toml` declares.
- `ms check --only lint --deny-warnings` fails the build, and `--fix` inserts the minimal permission line.
- Pass a capability (an interface value) and the function stays pure and easy to test.

[Effects and permissions](core-language/functions/effects.md) covers every rule.

Read on: [ownership](core-language/types/references.md), [errors as values](core-language/errors/_index.md), [effects](core-language/functions/effects.md), [diagnostics](developer-tooling/source/diagnostics.md), and [concurrency](core-language/concurrency/_index.md).

{{< docs-home part="proof" >}}

{{< docs-home part="paths" >}}

{{< docs-home part="status" >}}
