// conform: tags=ownership,tier-core
// conform: phase=check
// The pieces `split` and `lines` visit are views of the text, so storing one in a list needs `.clone()`.

fn pieces(text &String) List[String] {
	var out List[String] = []
	for piece in text.split(".") {
		out.append(piece)
	}
	return out
}

fn kept(text &String) List[String] {
	var out List[String] = []
	for piece in text.lines() {
		out.append(piece.clone())
	}
	return out
}

fn main() Void {
	print(pieces("a.b").length() + kept("a\nb").length())
}
// expect-error: MS3000 8:13 cannot move borrowed value `piece` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
