// conform: tags=closures,diagnostics,tier-core
// conform: phase=check
import Promise, promise from "@std/concurrency/promise.ms"

fn later() fn() Promise[Int] {
	xs := [1, 2, 3]
	return () => promise(() => ok(xs.length().to_int() or 0))
}
// expect-error: MS3000 7:18 escaping closure cannot borrow `xs`; clone `xs` first or move it at its last use
