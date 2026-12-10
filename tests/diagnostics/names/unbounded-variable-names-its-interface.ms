// conform: tags=diagnostics,generics,tier-core
// conform: phase=check
// conform: origin=bug bash: `x.clone()` on an unbounded T suggested the placeholder `T Contract` instead of `T Clonable`
fn copy[T](x &T) T {
	return x.clone()
}
// expect-error: MS2001 5:14 unknown or ambiguous member clone on T; T has no bound, so it has no operations: bound it where it is declared, as in `fn f[T Clonable]` for a function or `fn var Repository[T Clonable].add` for a method of a generic type
