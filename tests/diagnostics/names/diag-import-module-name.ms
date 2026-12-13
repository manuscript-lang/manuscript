// conform: tags=diagnostics,tier-core
// conform: phase=check
import json from "@std/data/json.ms"

export fn main() Int {
	return 0
}
// expect-error: MS2002 3:8-3:12 module does not export json; json is exported by "@std/net/http.ms"
// expect-fix: 3:18-3:37 "\"@std/net/http.ms\""
