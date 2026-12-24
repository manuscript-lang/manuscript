// conform: tags=diagnostics,tier-core
// conform: phase=check
import (
	map_from_entries from "@std/collections/collections.ms",
)

type Door {
	id Int
}

fn move Door.close() Void! => ok()

fn bad_non_clonable_value(entries &List[MapEntry[String, Door]]) Map[String, Door] {
	return map_from_entries(entries)
}
// expect-error: MS3000 14:12 Door does not satisfy Clonable; it is or holds a Closeable resource, which has one owner and closes once, so it cannot be cloned; move it, or use it in place
