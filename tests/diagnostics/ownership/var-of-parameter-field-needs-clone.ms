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
// expect-error: MS3000 16:5 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
