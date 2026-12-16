// conform: tags=ownership,records
// conform: phase=check
type Ref {
	name &String
	at UInt
}

fn refs(names &List[String]) List[Ref] {
	var out = List[Ref]()
	for i in 0..names.length() {
		out.append(Ref(names[i], i))
	}
	return out
}

fn bad() List[Ref] {
	local := ["x"]
	var out = List[Ref]()
	out.append(Ref(local[0], 0))
	return out
}

fn main() Void {
	var names = ["a", "b"]
	out := refs(names)
	names.append("c")
	print(out[0].name)
}
// expect-error: MS3000 13:5 returned value borrows from `names`, which is not marked `hold`; mark `names` as `hold` or return `.clone()`
// expect-error: MS3000 20:5 returned borrow outlives local `local`; return an owned value or borrow from a `hold` parameter
