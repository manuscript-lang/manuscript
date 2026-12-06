// conform: tags=diagnostics,ownership,tier-core
// conform: phase=check
type Person {
	name String
}

fn mutate_while_borrowed(f fn(hold Person) &String) Void {
	var p = Person(name: "alice")
	v := f(p)
	p.name = "bob"
	print(v)
}
// expect-error: MS3000 10:7 cannot change `p.name` while `v` borrows it (binding of a part of it, at 9:5); finish using `v` before this, or give `v` its own value by ending its initializer with `.clone()`
