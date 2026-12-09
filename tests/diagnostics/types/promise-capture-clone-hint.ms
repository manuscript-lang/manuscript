// conform: tags=closures,diagnostics,tier-core
// conform: phase=check
import Promise, promise from "@std/concurrency/promise.ms"

fn later() fn() Promise[Int] {
	xs := [1, 2, 3]
	return () => promise(() => ok(xs.length().to_int() or 0))
}
// expect-error: MS3000 7:26 this closure outlives the statement but captures `xs`, which is borrowed, not owned; keep the closure local so it borrows, or take the parameter by `move`; bind `own := xs.clone()` only as a last resort
