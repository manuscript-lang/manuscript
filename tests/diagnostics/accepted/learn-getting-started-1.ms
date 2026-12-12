// conform: tags=control-flow,diagnostics,formatter,interpolation,modules,stdlib-io,stdlib-process,tier-io
// conform: phase=check,parse
// conform: origin=documentation/learn/getting-started.md:33
import args from "@std/os/process.ms"

fn main() Void {
	print(f"Arguments: {args().length()}")
}
// expect-exit: 0
