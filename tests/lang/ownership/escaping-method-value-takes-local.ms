// conform: tags=ownership,tier-core
// conform: phase=run
// An escaping bound method value on an owned immutable local at its last use
// moves the local into the closure without an implicit copy.

interface Greeter {
	fn greet() String
}

type Person {
	name String
}

fn Person.greet() String {
	return "hello " + self.name
}

fn make_direct() fn() UInt {
	xs := ["a".repeat(20)]
	return xs.length
}

fn make_via_binding() fn() UInt {
	xs := ["a".repeat(20), "b".repeat(20)]
	f := xs.length
	return f
}

fn make_iface_direct() fn() String {
	g Greeter := Person(name: "world".repeat(4))
	return g.greet
}

fn make_iface_via_binding() fn() String {
	g Greeter := Person(name: "again".repeat(4))
	f := g.greet
	return f
}

export fn main() Void {
	f1 := make_direct()
	f2 := make_via_binding()
	f3 := make_iface_direct()
	f4 := make_iface_via_binding()
	print(f1())
	print(f2())
	print(f3())
	print(f4())
}
// expect-exit: 0
// expect-stdout: 1
// expect-stdout: 2
// expect-stdout: hello worldworldworldworld
// expect-stdout: hello againagainagainagain
