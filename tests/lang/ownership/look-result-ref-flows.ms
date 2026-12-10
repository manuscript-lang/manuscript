// conform: tags=ownership,try-result
// conform: phase=run
type Box {
	names List[String]
}

fn hold Box.pick(i UInt) &String! {
	if i >= self.names.length() { return error(Error(f"out of range at {i}")) }
	return ok(self.names[i])
}

fn hold Box.again(i UInt) &String! {
	return self.pick(i)
}

fn hold Box.via(i UInt) &String! {
	s := self.pick(i)?
	return ok(s)
}

fn length_of(b &Box, i UInt) UInt! {
	s := b.pick(i)?
	return ok(s.length())
}

fn main() Void {
	b := Box(["abc", "de"])
	print(b.pick(0))
	print(b.again(1))
	print(b.via(1))
	print(b.via(9))
	print(b.pick(7).is_error())

	match b.pick(1) {
		ok(v) => print(v)
		error(e) => print(e.message)
	}

	print(length_of(b, 0))
	print(length_of(b, 5))

	r := b.pick(0)
	print(r.get())
}
// expect-exit: 0
// expect-stdout: ok(abc)
// expect-stdout: ok(de)
// expect-stdout: ok(de)
// expect-stdout: error(Error(details: Map(), kind: null, message: out of range at 9))
// expect-stdout: true
// expect-stdout: de
// expect-stdout: ok(3)
// expect-stdout: error(Error(details: Map(), kind: null, message: out of range at 5))
// expect-stdout: abc
