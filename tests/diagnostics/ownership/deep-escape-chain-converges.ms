// conform: tags=ownership,closures
// conform: phase=check
fn h14(move f fn() Int) fn() Int {
	return f
}

fn h13(move f fn() Int) fn() Int {
	return h14(f)
}

fn h12(move f fn() Int) fn() Int {
	return h13(f)
}

fn h11(move f fn() Int) fn() Int {
	return h12(f)
}

fn h10(move f fn() Int) fn() Int {
	return h11(f)
}

fn h09(move f fn() Int) fn() Int {
	return h10(f)
}

fn h08(move f fn() Int) fn() Int {
	return h09(f)
}

fn h07(move f fn() Int) fn() Int {
	return h08(f)
}

fn h06(move f fn() Int) fn() Int {
	return h07(f)
}

fn h05(move f fn() Int) fn() Int {
	return h06(f)
}

fn h04(move f fn() Int) fn() Int {
	return h05(f)
}

fn h03(move f fn() Int) fn() Int {
	return h04(f)
}

fn h02(move f fn() Int) fn() Int {
	return h03(f)
}

fn h01(move f fn() Int) fn() Int {
	return h02(f)
}

fn main() Void {
	s := "hello".clone()
	f := h01(() => (s.length().to_int() or 0))
	print(s)
	print(f())
}
// expect-error: MS3000 61:14 this closure outlives the statement, so it takes `s` with it, but `s` is used again at 62:11; move it at its last use, or `s.clone()` only if the original is still needed
