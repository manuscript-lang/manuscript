// conform: tags=diagnostics
// conform: phase=check
import (
	stdout from "@std/io/io.ms",
	args from "@std/os/env.ms",
)

fn main() Void! {
	message := f"Arguments: {args().length()}\n"
	stdout().write(message)?
}
// expect-error: MS2002 5:5-5:9 module does not export args; args is exported by "@std/os/process.ms"
// expect-fix: 5:15-5:31 "\"@std/os/process.ms\""
// expect-error: MS2001 9:30 unknown binding args; import args from "@std/os/process.ms"
// expect-fix: 1:1-1:1 "import args from \"@std/os/process.ms\"\n"
