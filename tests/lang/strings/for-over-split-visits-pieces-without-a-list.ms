// conform: tags=strings,tier-core
// conform: phase=run
// `for piece in text.split(sep)` visits the pieces by offset: empty pieces, a trailing separator,
// an empty text, a multi-byte separator, an empty separator over multi-byte text,
// `continue` and `break` all match the list the split would build.
fn show(text, sep &String) Void {
	var out = ""
	var n = 0

	for piece in text.split(sep) {
		n += 1
		if piece == "skip" { continue }
		if piece == "stop" { break }

		out += f"[{piece}]"
	}

	print(f"{n} {out}")
}

fn main() Int {
	show("", ",")
	show("", "")
	show("a", ",")
	show(",", ",")
	show("a,b,,c,", ",")
	show(",,a", ",")
	show("a--b----c", "--")
	show("héllo wörld", "")
	show("ab", "")
	show("a,skip,b,stop,c", ",")
	show("x", "xyz")
	show("one two  three", " ")

	var total UInt = 0
	var text = ""
	for i in 0..1000 {
		text += f"line{i}\n"
	}
	for line in text.split("\n") {
		total += line.length()
	}
	print(f"{total}")
	return 0
}
