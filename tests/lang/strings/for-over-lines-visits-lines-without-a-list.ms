// conform: tags=strings,tier-core
// conform: phase=run
// `for line in text.lines()` visits the lines by byte offset with no list: a line feed or a
// carriage return and line feed ends a line, a lone carriage return stays, and a final line
// counts only when it is not empty. Each walk equals the list the same call builds.
import stdout from "@std/io/io.ms"

fn walked(text &String) String {
	var out = ""

	for line in text.lines() {
		out += f"[{line}]"
	}

	return out
}

fn listed(text &String) String {
	var out = ""
	lines := text.lines()

	for i in 0..lines.length() {
		out += f"[{lines[i]}]"
	}

	return out
}

fn show(text &String) Void {
	a := walked(text)
	b := listed(text)
	void stdout().write(f"{a} {a == b}\n")
}

fn main() Void {
	show("")
	show("\n")
	show("a")
	show("a\n")
	show("a\n\n")
	show("a\r")
	show("a\r\nb\r\n")
	show("\r\n\r\n")
	show("one\ntwo\nthree")
	show("h\u{e9}llo\nw\u{f6}rld\n")
	show("a long line that is longer than fifteen bytes\nshort\nanother quite long line here\n")

	var kept List[String] = []
	text := "first line is long enough to be on the heap\nsecond line is long enough too\n"

	for line in text.lines() {
		kept.append(line.clone())
	}

	void stdout().write(f"{kept.length()} {kept[1]}\n")

	var n = 0

	for line in "x\ny\nz\n".lines() {
		if line == "y" { continue }
		if line == "z" { break }

		n += 1
	}

	void stdout().write(f"{n}\n")
}
