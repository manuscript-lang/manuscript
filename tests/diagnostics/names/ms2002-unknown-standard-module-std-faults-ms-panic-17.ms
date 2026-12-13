// conform: tags=diagnostics
// conform: phase=check
import panic from "@std/faults.ms"

fn run() Int {
	boom := fn(value Int) Int => panic(message: "closure failed")
	return boom(value: 1)
}

test "fault" {
	run()
}
// expect-error: MS2002 3:8-3:13 unknown standard module @std/faults.ms; panic is exported by "@std/core.ms"
// expect-fix: 3:19-3:35 "\"@std/core.ms\""
// expect-error: MS2001 6:34 unknown binding panic; import panic from "@std/core.ms"
// expect-fix: 1:1-1:1 "import panic from \"@std/core.ms\"\n"
