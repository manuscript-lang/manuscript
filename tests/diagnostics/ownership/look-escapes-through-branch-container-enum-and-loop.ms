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
// expect-error: MS3000 21:9 this stores a value that looks at `inner` (bound at 20:9) in a place that is used after `inner` ends; declare the owner before the place that holds the view, or end the holder's use before the owner ends
// expect-error: MS3000 34:9 this stores a value that looks at `inner` (bound at 32:9) in a place that is used after `inner` ends; declare the owner before the place that holds the view, or end the holder's use before the owner ends
// expect-error: MS3000 48:9 this stores a value that looks at `inner` (bound at 47:9) in a place that is used after `inner` ends; declare the owner before the place that holds the view, or end the holder's use before the owner ends
// expect-error: MS3000 59:9 this stores a value that looks at `inner` (bound at 58:9) in a place that is used after `inner` ends; declare the owner before the place that holds the view, or end the holder's use before the owner ends
// expect-error: MS3000 72:9 this stores a value that looks at `item` (bound at 71:5) in a place that is used after `item` ends; declare the owner before the place that holds the view, or end the holder's use before the owner ends
