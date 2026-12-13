// conform: tags=diagnostics
// conform: phase=check
import (
	panic from "@std/faults.ms",
	filesystem from "@std/os/fs.ms",
)

export fn other() Int => return 4

test "source" {
	if other() != 4 { return panic("bad other") }

	if data := filesystem().read_file(path: "fixture.txt", max_bytes: 1024) {
		if data.length() != 7 { return panic("wrong fixture size") }
	} else {
		return panic("library fixture cwd changed")
	}
}
// expect-error: MS2002 4:5-4:10 unknown standard module @std/faults.ms; panic is exported by "@std/core.ms"
// expect-fix: 4:16-4:32 "\"@std/core.ms\""
// expect-error: MS2002 5:5-5:15 module does not export filesystem; run 'ms search filesystem' to find it
// expect-error: MS2001 11:30 unknown binding panic; import panic from "@std/core.ms"
// expect-fix: 1:1-1:1 "import panic from \"@std/core.ms\"\n"
// expect-error: MS2001 13:16 unknown binding filesystem; run 'ms search filesystem' to look up stdlib or project symbols
// expect-error: MS2001 14:40 unknown binding panic; import panic from "@std/core.ms"
// expect-fix: 1:1-1:1 "import panic from \"@std/core.ms\"\n"
// expect-error: MS2001 16:16 unknown binding panic; import panic from "@std/core.ms"
// expect-fix: 1:1-1:1 "import panic from \"@std/core.ms\"\n"
