// conform: tags=diagnostics,closures,generics,tier-core
// conform: phase=check
// conform: origin=ms-check/tests/messages.rs
fn broken(first &Missing, second Int) Int => 1

fn apply[T](callback fn(&T, &String) Int) Void => return

fn exercise() Void {
	apply(broken)
}
// expect-error: MS2001 4:18 unknown type Missing; run 'ms search Missing' to look up standard or project types
// expect-error: MS3080 9:11 conflicting generic inference; arguments imply different types for one type parameter, so make them the same type or give type arguments explicitly, e.g. f[Int](...)
