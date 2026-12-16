// conform: tags=ownership,records
// conform: phase=check
// A look record cannot escape its source's block through if/match, a list literal, an
// enum case, or a for-loop element over a temporary; a loop over an outer list stays
// valid.
type View {
	text &String
}

enum Holder {
	wrap(v View)
	empty
}

fn via_if(flag Bool) Void {
	outer := "outer"
	var held = View(outer)

	if flag {
		inner := "a".repeat(40)
		held = if flag { View(inner) } else { View(outer) }
	}

	print(held.text)
}

fn via_match(n Int) Void {
	outer := "outer"
	var held = View(outer)

	if n > 0 {
		inner := "a".repeat(40)

		held = match n {
			1 => View(inner)
			_ => View(outer)
		}
	}

	print(held.text)
}

fn via_list(flag Bool) Void {
	var xs = List[View]()

	if flag {
		inner := "a".repeat(40)
		xs = [View(inner)]
	}

	print(xs.length())
}

fn via_enum(flag Bool) Void {
	var h = Holder.empty

	if flag {
		inner := "a".repeat(40)
		h = Holder.wrap(View(inner))
	}

	match h {
		wrap(v) => print(v.text)
		empty => print("empty")
	}
}

fn via_for_temp() Void {
	outer := "outer"
	var held = View(outer)
	for item in ["a".repeat(40)] {
		held = View(item)
	}
	print(held.text)
}

fn via_for_outer(xs &List[String]) Void {
	outer := "outer"
	var held = View(outer)
	for item in xs {
		held = View(item)
	}
	print(held.text)
}
// expect-error: MS3000 21:9 borrowed value cannot be stored in `held` because `inner` lives in a shorter scope; clone it or move `inner` to an outer scope
// expect-error: MS3000 19:5 borrow `held` outlives its owner `inner`; declare `inner` in an outer scope or clone before storing
// expect-error: MS3000 34:9 borrowed value cannot be stored in `held` because `inner` lives in a shorter scope; clone it or move `inner` to an outer scope
// expect-error: MS3000 31:5 borrow `held` outlives its owner `inner`; declare `inner` in an outer scope or clone before storing
// expect-error: MS3000 48:9 borrowed value cannot be stored in `xs` because `inner` lives in a shorter scope; clone it or move `inner` to an outer scope
// expect-error: MS3000 46:5 borrow `xs` outlives its owner `inner`; declare `inner` in an outer scope or clone before storing
// expect-error: MS3000 59:9 borrowed value cannot be stored in `h` because `inner` lives in a shorter scope; clone it or move `inner` to an outer scope
// expect-error: MS3000 57:5 borrow `h` outlives its owner `inner`; declare `inner` in an outer scope or clone before storing
// expect-error: MS3000 72:9 borrowed value cannot be stored in `held` because `` lives in a shorter scope; clone it or move `` to an outer scope
// expect-error: MS3000 71:5 borrow `held` outlives its owner ``; declare `` in an outer scope or clone before storing
