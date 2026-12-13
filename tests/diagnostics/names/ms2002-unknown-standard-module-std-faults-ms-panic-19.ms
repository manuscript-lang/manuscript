// conform: tags=diagnostics
// conform: phase=check
import panic from "@std/faults.ms"

test "check must not execute tests" {
	return panic("check must not execute tests")
}
// expect-error: MS2002 3:8-3:13 unknown standard module @std/faults.ms; panic is exported by "@std/core.ms"
// expect-fix: 3:19-3:35 "\"@std/core.ms\""
// expect-error: MS2001 6:12 unknown binding panic; import panic from "@std/core.ms"
// expect-fix: 1:1-1:1 "import panic from \"@std/core.ms\"\n"
