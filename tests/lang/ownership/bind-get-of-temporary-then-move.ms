// conform: tags=ownership,try-result,tier-stdlib
// conform: phase=run
// A name bound to `.get()` of a temporary Result owns the payload, so returning or moving it needs no copy.
import compile, Regex from "@std/regex.ms"

fn make() String! {
	return ok("abc".upper())
}

fn text() String {
	s := make().get()
	return s
}

fn pattern() Regex {
	re := compile("(a+)").get()
	return re
}

fn kept() Void {
	s := make().get()
	print(s)
	other := s
	print(other)
}

fn main() Void {
	print(text())
	print(pattern().matches("aa"))
	kept()
}
// expect-exit: 0
// expect-stdout: ABC
// expect-stdout: true
// expect-stdout: ABC
// expect-stdout: ABC
