// conform: tags=ownership,records
// conform: phase=check
type Ref {
	name &String
	at UInt
}

fn refs(hold names &List[String]) List[Ref] {
	var out = List[Ref]()
	for i in 0..names.length() {
		out.append(Ref(names[i], i))
	}
	return out
}

fn main() Void {
	var names = ["a", "b"]
	out := refs(names)
	names.append("c")
	print(out[0].name)
}
// expect-error: MS3000 19:11 cannot mutate `names` while a borrow of it is still live; finish using the borrow first, or clone before mutating
