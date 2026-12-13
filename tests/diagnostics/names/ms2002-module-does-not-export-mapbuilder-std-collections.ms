// conform: tags=diagnostics
// conform: phase=check
import MapBuilder from "@std/collections/collections.ms"

type MapBuilder {
	value Int
}
// expect-error: MS2002 3:8-3:18 module does not export MapBuilder; run 'ms search MapBuilder' to find it
