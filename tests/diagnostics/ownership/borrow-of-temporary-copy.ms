// conform: tags=ownership,sets
// conform: phase=check
fn first_of(hold s &Set[String]) &String? {
	return s.values().first()
}

fn main() Void {
	var s = Set[String]()
	s.add("a")
	print(first_of(s))
}
// expect-error: MS3000 4:5 returned borrow outlives temporary value; bind the owner to a `hold` parameter or return an owned value
