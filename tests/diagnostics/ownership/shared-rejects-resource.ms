// conform: tags=ownership,tier-core
// conform: phase=check
// Shared[T] requires T Clonable, so Closeable resources (such as Pipe or user types
// with close()) and look records (&T fields) are rejected at compile time rather than
// silently skipping close() or escaping their borrow.
import (
	pipe from "@std/io/io.ms",
	shared from "@std/shared.ms",
)

type Guard {
	id Int
}

fn move Guard.close() Void! {
	return ok(void)
}

type View {
	text &String
}

fn share_pipe() Void {
	p := pipe[Int](4)
	_ := shared(p)
}

fn share_guard() Void {
	g := Guard(id: 1)
	_ := shared(g)
}

fn share_view(s &String) Void {
	v := View(text: s)
	_ := shared(v)
}
