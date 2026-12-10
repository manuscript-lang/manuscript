// conform: tags=scope-cleanup,tier-io
// conform: phase=run
// conform: origin=value-semantics-audit
import Closeable from "@std/core.ms"

// An optional nested in an optional still owns the resource inside it.
type Door {
	name String
}

fn move Door.close() Void! {
	print(f"closed {self.name}")
}

fn nested(n &String) Door?? {
	inner Door? := Door(n.clone())
	return inner
}

fn main() Void {
	bound := nested("bound")
	present := nested("temporary") != null
	print(f"end {(bound != null)} {present}")
}
// expect-exit: 0
// expect-stdout: closed temporary
// expect-stdout: end true true
// expect-stdout: closed bound
