// conform: tags=diagnostics
// conform: phase=check
import (
	filesystem from "@std/os/fs.ms",
	expect_true, fail from "@std/test/test.ms",
)

test "fixture next to the manifest" {
	match filesystem().read_file(path: "golden/input.txt", max_bytes: 1024) {
		ok(data) => {
			if data.length() != 7 {
				return fail("wrong fixture size")
			}
		}
		error(_) => {
			return fail("fixture not found")
		}
	}
}
// expect-error: MS2002 4:5-4:15 module does not export filesystem; run 'ms search filesystem' to find it
// expect-error: MS2001 9:11 unknown binding filesystem; run 'ms search filesystem' to look up stdlib or project symbols
