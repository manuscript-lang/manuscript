// conform: tags=ownership,interfaces,tier-core
// conform: phase=run
// An interface operation with a `&T` result returns the address of a part of a `hold`
// argument, as a function does. So a call through an interface reads the part in
// place, a function can hand the address on as its own `&T` result, and a `var` bound
// to the call and changed in place changes the owner. Text stays a view by value,
// also where an operation of a generic interface makes text. A map meets such an
// operation with its own `get`, which names the entry.
type Big {
	name String
	items List[Int]
	n Int
}

interface Source {
	hold fn big() &Big
	hold fn items() &List[Int]
	hold fn maybe(present Bool) &Big?
}

interface Lookup {
	hold fn get(key &String) &Big?
}

interface Part[K] {
	hold fn part() &K
}

type Owner {
	inner Big
}

type Named {
	name String
}

fn hold Owner.big() &Big => self.inner

fn hold Owner.items() &List[Int] => self.inner.items

fn hold Owner.maybe(present Bool) &Big? {
	if present {
		return self.inner
	}
	return null
}

fn hold Owner.part() &Big => self.inner

fn hold Named.part() &String => self.name

fn through(hold s &Source) &List[Int] => s.items()

fn generic[T Source](hold s &T) &Big => s.big()

fn part_of[K](hold p &Part[K]) &K => p.part()

fn grow(var s &Source) Void {
	var xs = s.items()
	xs.append(9)
}

fn main() Void {
	o := Owner(Big("n", [1, 2], 3))
	print(through(o).length())
	print(generic(o).n)

	s Source := Owner(Big("s", [4], 5))
	print(s.maybe(false) == null)

	r := s.maybe(true)
	if r != null {
		print(r.items.length())
	}

	var t Source = Owner(Big("m", [5], 1))
	grow(t)
	print(t.items())

	a Part[Big] := Owner(Big("part", [], 6))
	b Part[String] := Named("named")
	print(part_of(a).name)
	print(part_of(b))

	var m = Map[String, Big]()
	m["a"] = Big("in a map", [], 4)

	g Lookup := m
	found := g.get("a")
	if found != null {
		print(found.name)
	}
	print(g.get("zz") == null)
}
