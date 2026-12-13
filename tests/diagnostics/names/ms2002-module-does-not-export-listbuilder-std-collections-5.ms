// conform: tags=diagnostics
// conform: phase=check
import (
	ListBuilder from "@std/collections/collections.ms",
	system from "@std/system.ms",
)

fn length(values &List[Int]) UInt {
	return values.length()
}

fn os_name() String {
	return system().info().os
}
// expect-error: MS2002 4:5-4:16 module does not export ListBuilder; run 'ms search ListBuilder' to find it
// expect-error: MS2002 5:5-5:11 unknown standard module @std/system.ms; did you mean "@std/os/system.ms"?
// expect-fix: 5:17-5:33 "\"@std/os/system.ms\""
// expect-error: MS2001 13:12 unknown binding system; run 'ms search system' to look up stdlib or project symbols
