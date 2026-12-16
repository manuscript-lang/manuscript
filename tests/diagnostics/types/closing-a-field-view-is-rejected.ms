// conform: tags=scope-cleanup,diagnostics,tier-core
// conform: phase=check
// `inner := h.inner` is a view: `h` keeps owning the field, so closing the view would close it twice.
type Inner {
	id Int
}

fn move Inner.close() Void! {
	print(f"inner {self.id}")
}

type Holder {
	name String
	inner Inner
}

fn consume(h Holder) Void! {
	inner := h.inner
	inner.close()?
}
// expect-error: MS3000 19:11 cannot move borrowed value `inner` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
