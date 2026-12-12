// conform: tags=ownership,records,tier-core
// conform: phase=run
// A number read out of a field of a borrowed result is a copy: the name holds
// no borrow of the owner, so the owner can change while the name is in use.
// expect-stdout: 2
type Span {
	file, start, end UInt32
}

type Ast {
	spans List[Span]
}

fn hold Ast.span(id UInt32) &Span => self.spans[id.to_int().to_uint64_wrapping()]

type P {
	ast Ast
	pos Int
	flag Bool
}

fn var P.bump() Void {
	self.pos += 1
}

fn P.use(s UInt32) UInt32 => s + 1

fn var P.run(t UInt32) UInt32 {
	start := self.ast.span(t).start
	self.pos += 1
	self.bump()
	return self.use(start)
}

fn main() Void {
	var p = P(Ast([Span(0, 1, 2)]), 0, true)
	print(p.run(0))
}
