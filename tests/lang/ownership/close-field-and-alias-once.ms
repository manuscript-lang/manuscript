// conform: tags=ownership,scope-cleanup
// conform: phase=run
// A field closed through its path, and an owner closed through an alias name, each
// close once.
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

fn through_path(move h Holder) Void! {
	h.inner.close()?
}

fn through_alias(move i Inner) Void! {
	j := i
	j.close()?
}

fn main() Void! {
	through_path(Holder("h", Inner(1)))?
	through_alias(Inner(2))?
	print("done")
}
