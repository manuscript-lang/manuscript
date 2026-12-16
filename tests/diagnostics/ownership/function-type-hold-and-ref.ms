// conform: tags=diagnostics,ownership,tier-core
// conform: phase=check
type Person {
	name String
}

fn non_hold_param(p &Person) String {
	f := fn(q &Person) &String => q.name
	return f(p).clone()
}

fn captured_borrow(p &Person) String {
	outer := Person(name: "captured")
	f := fn(hold q &Person) &String => outer.name
	return f(p).clone()
}
// expect-error: MS3000 8:35 returned value borrows from a parameter not marked `hold`; mark the source parameter `hold` or return `.clone()`
