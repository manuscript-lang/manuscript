// conform: tags=diagnostics
// conform: phase=check
import ListBuilder from "@std/collections/collections.ms"

A := 1
B := 2

fn f() Int {
	return A + B
}
// expect-error: MS2002 3:8-3:19 module does not export ListBuilder; run 'ms search ListBuilder' to find it
