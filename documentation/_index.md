+++
title = "Manuscript: Simple like Go. Safe and fast like Rust."
weight = 1
bookToC = false
description = "A compiled language for code written by agents. One owner per value with no GC, no lifetimes, no async, and one tool."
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

An effect must be permitted by every caller that reaches it:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import write_file from "@std/os/fs.ms"

// ms: effect db.write
// ms: allow_effect std.fs.write
fn save(order &String) Void! {
    return write_file("orders.log", order).wait()
}
fn audit(total Int) Void! {
    return save(f"{total}")
    // warning MSL116: `audit` reaches db.write: audit -> save
}
```

</div>

Read on: [ownership](core-language/types/references.md), [errors as values](core-language/errors/_index.md), [effects](core-language/functions/effects.md), [diagnostics](developer-tooling/source/diagnostics.md), and [concurrency](core-language/concurrency/_index.md).

{{< docs-home part="proof" >}}

{{< docs-home part="paths" >}}

{{< docs-home part="status" >}}
