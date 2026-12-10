// conform: tags=ownership,alternatives
// conform: phase=run
// `match name { Case(parts) => .. }` on an optional narrowed by `name != null`, read for the last time, hands its payload to
// the arms: the arm that binds a part takes it out of an owned value, not out of a
// borrow of the optional.
enum Js {
	Num(n Int)
	Arr(items List[Js])
}

fn member(j &Js) Js? {
	match j {
		Js.Arr(items) => return Js.Arr(items: items.clone())
		_ => return null
	}
}

fn value(j &Js) Int {
	match j {
		Js.Num(n) => return n
		_ => return 0
	}
}

fn total(j &Js) Int {
	changes := member(j)
	var count = 0

	if changes != null {
		match changes {
			Js.Arr(items) => {
				for item in items {
					count += value(item)
				}
			}
			_ => void
		}
	}

	return count
}

fn main() Int {
	print(total(Js.Arr([Js.Num(n: 2), Js.Num(n: 3)])))
	print(total(Js.Num(n: 1)))
	return 0
}
