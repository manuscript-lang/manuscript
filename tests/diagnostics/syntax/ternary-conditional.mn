// conform: tags=diagnostics
// conform: phase=check
fn main() Void {
	x := 2
	label := x > 1 ? "big" : "small"
	print(label)
}
// expect-error: MS1000 5:22-5:27 expected end of statement, found text "big"; there is no 'c ? a : b': a postfix '?' passes an error or null on; choose with if c { a } else { b }
