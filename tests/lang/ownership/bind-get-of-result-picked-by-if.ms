// conform: tags=ownership,try-result
// conform: phase=run
// A name bound to an `if` that picks between two calls owns the Result, so `.get()` at
// its last use takes the payload and a `var` bound to it owns it (it used to be treated
// as a borrow and released twice).
type Doc {
	items List[String]
	label String
}

fn short(label &String) Doc! {
	return ok(Doc([label.clone()], label.clone()))
}

fn long(label &String, more &List[String]) Doc! {
	return ok(Doc(more.clone(), label.clone()))
}

fn count(label &String, more &List[String]) UInt {
	res := if more.is_empty() { short(label) } else { long(label, more) }
	if res.is_error() { return 0 }

	var doc = res.get()
	doc.items.append("extra")
	return doc.items.length()
}

fn main() Int {
	print(count("a", List[String]()))
	print(count("b", ["x", "y"]))
	return 0
}
