// conform: tags=ownership,tier-core
// conform: phase=check
// A `&` result is the address of a part of a `hold` argument. A call through a function
// value hands its borrow back as a value, and so does a call that
// returns a value carrying borrows in its fields. Such a value stays in the function
// that made the call, so nothing read out of it can be the address a `&` result is.

type Person {
	tags List[String]
}

type TagsRef {
	tags &List[String]
}

fn hold Person.tag_list() &List[String] => self.tags

fn hold Person.tags_ref() TagsRef => TagsRef(self.tags)

fn through_value(f fn(hold &Person) &List[String], hold p &Person) &List[String] {
	return f(p)
}

fn through_carrier(hold p &Person) &List[String] {
	carried := p.tags_ref()
	return carried.tags
}

fn by_name(hold p &Person) &List[String] {
	return p.tag_list()
}

fn main() Void {
	p := Person(tags: ["a"])
	print(by_name(p))
}
// expect-error: MS3000 21:5 returned borrow outlives temporary value; bind the owner to a `hold` parameter or return an owned value
