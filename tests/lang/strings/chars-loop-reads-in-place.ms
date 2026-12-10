// conform: tags=strings,control-flow,tier-core
// conform: phase=run
import print from "@std/core.ms"

fn tally(text &String) UInt {
	var total UInt = 0

	for c in text.chars() {
		if c == "o" { continue }
		if c == "!" { break }

		total += c.length()
	}

	return total
}

fn main() Int {
	var seen List[String] = []
	for c in "aé日😀b".chars() { seen.append(c.clone()) }

	empty := ""
	var none = 0
	for _c in empty.chars() { none += 1 }

	long := "the quick brown fox jumps over the lazy dog ".repeat(3)
	var os = 0
	for c in long.chars() {
		if c == "o" { os += 1 }
	}
	print(f"{seen} {none} {os} {tally("foo bar! baz")} {tally("日本語o")}")
	return 0
}
