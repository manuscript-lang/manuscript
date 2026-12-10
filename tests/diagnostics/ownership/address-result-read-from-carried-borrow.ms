// conform: tags=ownership,tier-core
// conform: phase=check
// A `&` result is the address of a part of a `hold` argument. A call through a function
// value or an interface hands its borrow back as a value, and so does a call that
// returns a value carrying borrows in its fields. Such a value stays in the function
// that made the call, so nothing read out of it can be the address a `&` result is.

type Person {
	tags List[String]
}

type TagsRef {
	tags &List[String]
}

interface Tagged {
	hold fn tag_list() &List[String]
}

fn hold Person.tag_list() &List[String] => self.tags

fn hold Person.tags_ref() TagsRef => TagsRef(self.tags)

fn through_value(f fn(hold Person) &List[String], hold p Person) &List[String] {
	return f(p)
}

fn through_interface(hold t Tagged) &List[String] {
	return t.tag_list()
}

fn through_carrier(hold p Person) &List[String] {
	carried := p.tags_ref()
	return carried.tags
}

fn by_name(hold p Person) &List[String] {
	return p.tag_list()
}

fn main() Void {
	p := Person(tags: ["a"])
	print(by_name(p))
}
// expect-error: MS3000 25:12 a `&` result is the address of a part of a `hold` argument, but the call `f(...)` at 25:12 hands its result back as a value, so this function has no address to return; return a field or entry of the argument, or the result of a named function or method that returns `&`
// expect-error: MS3000 29:14 a `&` result is the address of a part of a `hold` argument, but the call `t.tag_list(...)` at 29:14 hands its result back as a value, so this function has no address to return; return a field or entry of the argument, or the result of a named function or method that returns `&`
// expect-error: MS3000 34:20 a `&` result is the address of a part of a `hold` argument, but the call `p.tags_ref(...)` at 33:18 hands its result back as a value, so this function has no address to return; return a field or entry of the argument, or the result of a named function or method that returns `&`
