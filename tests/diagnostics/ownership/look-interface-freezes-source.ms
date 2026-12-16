// conform: tags=ownership,interfaces
// conform: phase=check
interface Source {
	hold fn items() &List[String]
}

type Bag {
	names List[String]
}

fn hold Bag.items() &List[String] {
	return self.names
}

fn first(hold s &Source) &String {
	return s.items()[0]
}

fn main() Void {
	var b = Bag(["a", "b"])
	s := first(b)
	b.names.append("z")
	print(s)
}
// expect-error: MS3000 22:13 cannot mutate `b` while a borrow of it is still live; finish using the borrow first, or clone before mutating
