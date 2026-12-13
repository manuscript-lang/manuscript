// conform: tags=diagnostics
// conform: phase=check
import (
	List,  // keep
	ListBuilder,
) from "@std/collections/collections.ms"

fn count() Int => ListBuilder[Int]().freeze().length() + List[Int]().length()
// expect-error: MS2003 4:5-4:9 redundant prelude import List; remove List from this import and use its prelude declaration directly
// expect-fix: 4:5-4:10 ""
// expect-error: MS2002 5:5-5:16 module does not export ListBuilder; run 'ms search ListBuilder' to find it
// expect-error: MS2001 8:19 unknown binding ListBuilder; run 'ms search ListBuilder' to look up stdlib or project symbols
