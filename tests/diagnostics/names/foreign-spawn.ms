// conform: tags=diagnostics,stdlib-tasks,tier-core
// conform: phase=check
// conform: origin=foreign-syntax diagnostics
fn f() Void {
	spawn(() => 1)
}
// expect-error: MS2001 5:5 unknown binding spawn; import spawn from "@std/os/process.ms"
// expect-fix: 1:1-1:1 "import spawn from \"@std/os/process.ms\"\n"
