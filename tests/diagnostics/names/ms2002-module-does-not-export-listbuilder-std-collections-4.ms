// conform: tags=diagnostics
// conform: phase=check
import ListBuilder from "@std/collections/collections.ms"

fn answer() Int {
	return 42
}
// expect-error: MS2002 3:8-3:19 module does not export ListBuilder; run 'ms search ListBuilder' to find it
