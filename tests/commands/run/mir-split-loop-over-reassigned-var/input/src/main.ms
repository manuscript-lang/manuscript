// `ms build --emit mir` verifies after elaboration: a `var` one branch reassigns and a loop only
// reads keeps one value through the loop, so `split` and `chars` read the live value
// (#7284).
fn pieces(rest &String) UInt {
	var query = ""
	mark := rest.index_of("?")
	if mark != null {
		query = rest.slice(mark + 1, rest.length())
	}

	var n UInt = 0
	for pair in query.split("&") {
		n += pair.length()
	}
	for c in query.chars() {
		n += c.length()
	}
	return n
}

fn main() Int {
	return pieces("a?b&c").to_int() or 0
}
