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
// expect-error: MS3000 20:5 escaping method value cannot borrow `xs`; move `xs` at its last use or wrap in a closure
// expect-error: MS3000 22:5 returned borrow outlives local `xs`; return an owned `.clone()` instead
// expect-error: MS3000 27:5 escaping method value cannot borrow `g`; move `g` at its last use or wrap in a closure
// expect-error: MS3000 29:5 returned borrow outlives local `g`; return an owned `.clone()` instead
