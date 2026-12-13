// conform: tags=diagnostics
// conform: phase=check
import (
	panic from "@std/faults.ms",
	HttpResponse from "@std/net/http.ms",
	network from "@std/net/net.ms",
)

fn use() Void {
	shared := Map[Int, Int]()

	_server := network().serve(
		address: "127.0.0.1:0",
		handler: fn(request) HttpResponse {
			shared.add(key: 1, value: 2)
			return panic("unreached")
		}
	)
}
// expect-error: MS2002 4:5-4:10 unknown standard module @std/faults.ms; panic is exported by "@std/core.ms"
// expect-fix: 4:16-4:32 "\"@std/core.ms\""
// expect-error: MS2002 6:5-6:12 module does not export network; run 'ms search network' to find it
// expect-error: MS2001 12:16 unknown binding network; run 'ms search network' to look up stdlib or project symbols
