// conform: tags=control-flow,diagnostics,formatter,modules,stdlib-fs,stdlib-process,tier-io,try-result
// conform: phase=check,parse
// conform: origin=documentation/learn/common-tasks.md:94
import (
	write_file from "@std/os/fs.ms",
	args from "@std/os/process.ms",
)

fn run() Void! {
	path := ok_or(args().first().clone(), Error("invalid input", kind: "EINVAL"))?
	return write_file(path, "saved notes\n", replace: false).wait()
}

fn main() Void! {
	run()?
}
// expect-exit: 0
