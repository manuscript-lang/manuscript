// conform: tags=diagnostics
// conform: phase=check
import List, ListBuilder from "@std/collections/collections.ms"

fn count() Int => ListBuilder[Int]().freeze().length() + List[Int]().length()
// expect-error: MS2003 3:8-3:12 redundant prelude import List; remove List from this import and use its prelude declaration directly
// expect-fix: 3:8-3:14 ""
// expect-error: MS2002 3:14-3:25 module does not export ListBuilder; run 'ms search ListBuilder' to find it
// expect-error: MS2001 5:19 unknown binding ListBuilder; run 'ms search ListBuilder' to look up stdlib or project symbols
