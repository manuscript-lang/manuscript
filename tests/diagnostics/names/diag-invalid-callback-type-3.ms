// conform: tags=diagnostics,closures,generics,tier-core
// conform: phase=check
// conform: origin=ms-check/tests/messages.rs
fn broken(handler fn(&Missing) Int) Int => 1

fn apply[T, U](callback fn(&T) U) Void => return

fn exercise() Void {
	apply(broken)
}
// expect-error: MS2001 4:23 unknown type Missing; run 'ms search Missing' to look up standard or project types
