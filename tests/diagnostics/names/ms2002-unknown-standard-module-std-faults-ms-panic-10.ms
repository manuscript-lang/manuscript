// conform: tags=diagnostics
// conform: phase=check
import (
	panic from "@std/faults.ms",
	HttpResponse, HttpServerOptions from "@std/net/http.ms",
	network from "@std/net/net.ms",
)

fn run() Void {
	values := [0]
}
// expect-error: MS2002 4:5-4:10 unknown standard module @std/faults.ms; panic is exported by "@std/core.ms"
// expect-fix: 4:16-4:32 "\"@std/core.ms\""
// expect-error: MS2002 6:5-6:12 module does not export network; run 'ms search network' to find it
