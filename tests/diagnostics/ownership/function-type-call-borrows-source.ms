// conform: tags=diagnostics,ownership,tier-core
// conform: phase=check
type Person {
	name String
}

fn mutate_while_borrowed(f fn(hold &Person) &String) Void {
	var p = Person(name: "alice")
	v := f(p)
	p.name = "bob"
	print(v)
}
// expect-error: MS3000 10:5 cannot mutate `p` while `v` still borrows it; finish using `v` first, or clone before mutating
