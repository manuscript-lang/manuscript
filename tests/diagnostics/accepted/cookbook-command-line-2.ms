// conform: tags=control-flow,diagnostics,formatter,interpolation,modules,stdlib-io,stdlib-process,tier-io,try-result
// conform: phase=check,parse
// conform: origin=documentation/learn/common-tasks.md:39
import (
	stdout from "@std/io/io.ms",
	args from "@std/os/process.ms",
)

fn run() Void! {
	for name in args() {
		stdout().write(f"Hello, {name}!\n")?
	}
	return stdout().flush()
}

fn main() Void! {
	run()?
}
// expect-exit: 0
