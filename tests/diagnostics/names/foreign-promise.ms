// conform: tags=diagnostics,stdlib-tasks,tier-core
// conform: phase=check
// conform: origin=foreign-syntax diagnostics
fn f() Void {
	p := Promise()
}
// expect-error: MS2001 5:10 unknown binding Promise; import Promise from "@std/concurrency/promise.ms"
// expect-fix: 1:1-1:1 "import Promise from \"@std/concurrency/promise.ms\"\n"
