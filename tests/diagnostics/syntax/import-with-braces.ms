// conform: tags=diagnostics
// conform: phase=check
import { print } from "@std/core.ms"

fn main() Void {
	print("hi")
}
// expect-error: MS1000 3:8-3:9 imports take no braces; write 'import a, b from "path.ms"', or 'import (a, b) from "path.ms"' to wrap across lines
