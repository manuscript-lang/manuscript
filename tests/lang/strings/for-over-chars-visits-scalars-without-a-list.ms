// conform: tags=strings,tier-core
// conform: phase=run
// `for c in text.chars()` visits each scalar by byte offset with no list: the variable can be
// kept as a copy in a list, and left by `continue` and `break`; the text can be a
// call result, and an empty text runs the body never.
import stdout from "@std/io/io.ms"

fn word() String {
	return "x\u{e9}\u{20ac}\u{1d11e}y".clone()
}

fn main() Void {
	var kept List[String] = []
	var widths UInt = 0

	for c in word().chars() {
		widths += c.length()
		kept.append(c.clone())
	}

	void stdout().write(f"{kept.length()} {widths} {kept[2]}\n")

	var seen = ""

	for c in "ab,cd,ef".chars() {
		if c == "," { continue }
		if c == "e" { break }

		seen += c
	}

	void stdout().write(f"{seen}\n")

	var count UInt = 0
	for c in "".chars() {
		count += c.length() + 1
	}
	void stdout().write(f"{count}\n")
}
