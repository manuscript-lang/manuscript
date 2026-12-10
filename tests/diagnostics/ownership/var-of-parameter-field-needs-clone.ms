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

fn take(var o &Outer) Inner {
	var inner = o.inner
	inner.tags.append("taken")
	return inner
}

fn copy(var o &Outer) Inner {
	var inner = o.inner.clone()
	inner.tags.append("taken")
	return inner
}
// expect-error: MS3000 16:12 `inner` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `inner` a by-value parameter here
