// conform: tags=ownership,interfaces,closures,tier-core
// conform: phase=run
// A `&T` result is the address of a part of a `hold` argument however the call reaches
// its function: an interface operation, a function value that holds a named function
// or a lambda, a function value kept in a field. So the call reads the part in place,
// a function can hand the address on as its own `&T` result, and a `var` bound to the
// call and changed in place changes the owner. Text stays a view by value, also where
// a generic operation or function type makes text.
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

interface Part[K] {
	hold fn part() &K
}

type Owner {
	inner Big
}

type Named {
	name String
}

type Picker {
	pick fn(hold Owner) &List[Int]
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

fn through(hold s Source) &List[Int] => s.items()

fn generic[T Source](hold s T) &Big => s.big()

fn part_of[K](hold p Part[K]) &K => p.part()

fn grow(var s Source) Void {
	var xs = s.items()
	xs.append(9)
}

fn items_of(hold o Owner) &List[Int] => o.inner.items

fn count(f fn(hold Owner) &List[Int], hold o Owner) UInt => f(o).length()

fn hand_on(f fn(hold Owner) &List[Int], hold o Owner) &List[Int] => f(o)

fn grow_through(var o Owner, f fn(hold Owner) &List[Int]) Void {
	var xs = f(o)
	xs.append(7)
}

fn key_of[T, K](hold item T, key fn(hold T) &K) &K => key(item)

fn main() Void {
	var o = Owner(Big("n", [1, 2], 3))
	print(through(o).length())
	print(generic(o).n)

	s Source := Owner(Big("s", [4], 5))
	print(s.maybe(false) == null)
	r := s.maybe(true)
	if r != null {
		print(r.items.length())
	}
	grow(o)
	print(o.inner.items)

	var t Source = Owner(Big("m", [5], 1))
	grow(t)
	print(t.items())

	a Part[Big] := Owner(Big("part", [], 6))
	b Part[String] := Named("named")
	print(part_of(a).name)
	print(part_of(b))
	print(count(items_of, o))

	lambda := fn(hold x Owner) &List[Int] => x.inner.items
	print(count(lambda, o))
	grow_through(o, items_of)
	grow_through(o, lambda)
	print(hand_on(lambda, o))

	picker := Picker(items_of)
	print(picker.pick(o).length())
	print(key_of(o, fn(hold x Owner) &Big => x.inner).n)
	print(key_of(o, fn(hold x Owner) &String => x.inner.name))
}
