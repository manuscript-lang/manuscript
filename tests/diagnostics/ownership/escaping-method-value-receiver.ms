// conform: tags=ownership,tier-core
// conform: phase=check
// A bound method value that escapes its maker moves its receiver, so using the
// receiver again after binding the method value must be rejected.

interface Greeter {
	fn greet() String
}

type Person {
	name String
}

fn Person.greet() String {
	return "hello " + self.name
}

fn bad_uaf() fn() &String? {
	xs := ["alpha".repeat(20)]
	f := xs.first
	print(xs.length())
	return f
}

fn bad_iface_uaf() fn() String {
	g Greeter := Person(name: "world".repeat(10))
	f := g.greet
	print(g.greet())
	return f
}
// expect-error: MS3000 20:10 `xs` is moved here but used again at 21:11; a value has one owner, so move it only at its last use, borrow it where it is only read, or reorder so the move is last; pass `xs.clone()` only if a second owner is truly needed
// expect-error: MS3000 27:10 `g` is moved here but used again at 28:11; a value has one owner, so move it only at its last use, borrow it where it is only read, or reorder so the move is last; pass `g.clone()` only if a second owner is truly needed
