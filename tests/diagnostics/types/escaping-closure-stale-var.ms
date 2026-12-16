// conform: tags=closures,mutation,diagnostics,tier-core
// conform: phase=check
fn make() fn(Int) Int {
	var offset = 1
	factory := fn() fn(Int) Int {
		return inner => {
			return inner + offset
		}
	}
	nested := factory()
	offset = 100
	return nested
}
// expect-error: MS3000 5:5 escaping closure captures `var offset` which is mutated later; bind an immutable snapshot before the closure
