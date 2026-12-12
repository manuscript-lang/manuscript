// conform: tags=control-flow,diagnostics,faults,formatter,interpolation,modules,stdlib-io,stdlib-process,tier-io
// conform: phase=check,parse
// conform: origin=documentation/_index.md:10
import (
	stdout from "@std/io/io.ms",
	args from "@std/os/process.ms",
)

fn main() Void! {
	name := args().get_or(0, "world")
	message := f"Hello, {name}!\n"
	stdout().write(message)?
}
// expect-exit: 0
