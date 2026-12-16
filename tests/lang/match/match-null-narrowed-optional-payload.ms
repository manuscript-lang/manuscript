// conform: tags=match,optional,tier-core
// conform: phase=run
// Matching on a null-narrowed optional enum with a payload binding lowers cleanly.
enum Token {
	word(text String)
	empty
}

fn describe(t Token?) String {
	if t == null { return "none" }

	return match t {
		Token.word(s) => s.clone()
		Token.empty => "empty"
	}
}

fn main() Void {
	print(describe(Token.word("hello")))
	print(describe(Token.empty))
	print(describe(null))
}
// expect-exit: 0
// expect-stdout: hello
// expect-stdout: empty
// expect-stdout: none
