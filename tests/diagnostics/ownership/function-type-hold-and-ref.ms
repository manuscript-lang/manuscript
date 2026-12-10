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
// expect-error: MS3000 8:10 the closure's result is a part of `q`, which is not marked `hold`; mark the parameter `hold` so the result borrows it
// expect-error: MS3000 14:10 the closure's result is a part of a value it captures, but a closure returns a new value; build one from the part, or use the part in place without returning it
