// conform: tags=ownership,tier-core
// conform: phase=check
// A concrete type arm of an interface match and a list destructuring of a call both
// bind views: handing either to a new owner needs `.clone()`.
interface Named {
	fn label() String
}

type Tag {
	text String
}

fn Tag.label() String => self.text.clone()

type Box {
	tag Tag
}

fn unwrap_local() Box {
	n Named := Tag("hello")
	match n {
		Tag(t) => return Box(t)
		_ => return Box(Tag("none"))
	}
}

type TextBox {
	text String
}

fn make_list() List[String] => ["a", "b"]

fn destructure_call() TextBox {
	[a, _] := make_list()
	return TextBox(a)
}

fn destructure_call_cloned() TextBox {
	[a, _] := make_list()
	return TextBox(a.clone())
}
// expect-error: MS3000 22:30 `t` is a view of another value, not an owner, and cannot be moved here; take the owner with `move`, or pass `t.clone()`
// expect-error: MS3000 35:20 `a` is a view of another value, not an owner, and cannot be moved here; take the owner with `move`, or pass `a.clone()`
