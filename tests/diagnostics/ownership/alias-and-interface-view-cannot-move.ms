// conform: tags=ownership,tier-core
// conform: phase=check
// An immutable interface view of a local (`g Greeter := p`), a borrowed interface
// parameter, and a non-last-use immutable alias (`q := p` while `p` is still used)
// are views, not owners, and cannot be moved into a return, list, or struct.

interface Greeter {
	fn greet() String
}

type Person {
	name String
}

fn Person.greet() String {
	return "hello " + self.name
}

type Box {
	g Greeter
}

fn bad_iface_return() Greeter {
	p := Person(name: "world".repeat(4))
	g Greeter := p
	return g
}

fn bad_iface_struct() Box {
	p := Person(name: "world".repeat(4))
	g Greeter := p
	return Box(g: g)
}

fn bad_iface_param(g &Greeter) Box {
	return Box(g: g)
}

fn bad_alias_move() List[List[String]] {
	p := ["world".repeat(4)]
	q := p
	r := [q]
	print(p[0])
	return r
}
// expect-error: MS3000 26:12 `g` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `g` a by-value parameter here
// expect-error: MS3000 32:19 `g` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `g` a by-value parameter here
// expect-error: MS3000 36:19 `g` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `g` a by-value parameter here
// expect-error: MS3000 42:11 `q` is a borrow, not an owner, so it cannot be passed where the callee takes its argument; write that parameter `&T` to read it in place, or make `q` a by-value parameter here
