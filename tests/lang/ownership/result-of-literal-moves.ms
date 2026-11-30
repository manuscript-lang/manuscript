// conform: tags=ownership,lists,try-result,tier-core
// conform: phase=run
// `ok(1)` and `ok("a" + "b")` wrap a temporary, so the bound Result owns its value and can move into a list.
fn main() Void {
	n Int! := ok(1)
	s String! := ok("a" + "b")
	print(n.is_error())
	print(f"{[n]} {[s]}")
}
// expect-exit: 0
// expect-stdout: false
// expect-stdout: [ok(1)] [ok(ab)]
