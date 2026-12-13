// conform: tags=diagnostics,generics,tier-core
// conform: phase=check
// conform: origin=bug bash: `x.clone()` on an unbounded T suggested the placeholder `T Contract` instead of `T Clonable`
fn copy[T](x &T) T {
	return x.clone()
}
// expect-error: MS2001 5:14 unknown or ambiguous member clone on T
