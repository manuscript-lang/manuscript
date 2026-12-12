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
// expect-error: MS2002 4:5-4:16 module does not export ListBuilder; @std/collections/collections.ms exports: List, ListEntry, Numeric, Pair, Partition, SearchResult, filled, flatten, map_from_entries; namespace imports are unsupported, so import individual exports with 'import Name, OtherName from "@std/collections/collections.ms"'
// expect-error: MS2002 5:5-5:11 unknown standard module @std/system.ms; did you mean '@std/os/system.ms'?
// expect-error: MS2001 13:12 unknown binding system; declare it with 'system := ...' before use, define 'fn system(...) T { ... }', or import it from a module
