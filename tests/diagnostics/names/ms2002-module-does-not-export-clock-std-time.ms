// conform: tags=diagnostics
// conform: phase=check
import (
	stdout from "@std/io/io.ms",
	Instant, clock from "@std/time.ms",
)

export fn now() Instant {
	return clock().now()
}

export fn close_output() Void {
	stdout().close()
}
// expect-error: MS2002 5:14-5:19 module does not export clock; run 'ms search clock' to find it
// expect-error: MS2001 9:12 unknown binding clock; run 'ms search clock' to look up stdlib or project symbols
// expect-error: MS3000 13:5 this statement discards Void!, so a failure would be lost; write a trailing '?' to propagate it, 'if value := x' or 'match' to handle it, or 'void ...' to drop it on purpose
