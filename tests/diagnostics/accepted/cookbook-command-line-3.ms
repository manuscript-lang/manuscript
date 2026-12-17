// conform: tags=control-flow,diagnostics,formatter,modules,stdlib-fs,stdlib-io,stdlib-process,tier-io,try-result
// conform: phase=check,parse
// conform: origin=documentation/learn/common-tasks.md:63
import (
	stdout from "@std/io/io.ms",
	read_file from "@std/os/fs.ms",
	args from "@std/os/process.ms",
)

fn run() Void! {
	path := ok_or(args().first().clone(), Error("invalid input", kind: "EINVAL"))?
	text := ok_or(
		read_file(path, max_bytes: 1048576).wait()?.decode_utf8(),
		Error("invalid data", kind: "EBADMSG")
	)?
	stdout().write(text)?
	return stdout().flush()
}

fn main() Void! {
	run()?
}
// expect-exit: 0
