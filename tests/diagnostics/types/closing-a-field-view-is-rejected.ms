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

fn consume(move h Holder) Void! {
	inner := h.inner
	inner.close()?
}
// expect-error: MS3000 19:5 cannot pass `inner` as a `move` receiver: it is a view of a part of another value, which keeps owning it; end the owner itself, or take the part out of it
