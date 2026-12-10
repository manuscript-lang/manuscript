// conform: tags=diagnostics,ownership,tier-core
// conform: phase=check
// `var inner = o.inner` borrows the field of the `var` owner (issue 8753), so it cannot be
// returned as an owner: write the copy.
type Inner {
	tags List[String]
}

type Outer {
	inner Inner
}

fn take(var o Outer) Inner {
	var inner = o.inner
	inner.tags.append("taken")
	return inner
}

fn copy(var o Outer) Inner {
	var inner = o.inner.clone()
	inner.tags.append("taken")
	return inner
}
// expect-error: MS3000 16:12 `inner` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place
