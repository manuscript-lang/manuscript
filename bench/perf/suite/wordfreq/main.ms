import (
	stdin from "@std/io/io.ms",
	read_all from "@std/io/streams.ms",
)

fn main() Void {
	data := read_all(stdin(), null).get().decode_utf8() or ""
	var counts = Map[String, Int]()
	var total = 0
	text := data.lower()
	var start UInt? = null
	var i UInt = 0

	for c in text.chars() {
		if c == " " or c == "." or c == "\n" {
			begin := start

			if begin != null {
				total += 1
				counts.update(text.view(begin, i), 0, v => v + 1)
				start = null
			}
		} else if start == null {
			start = i
		}

		i += 1
	}

	begin := start

	if begin != null {
		total += 1
		counts.update(text.view(begin, i), 0, v => v + 1)
	}

	print(f"words: {total}")
	print(f"distinct: {counts.length()}")
	for e in counts.entries().sorted(
		(
			a, b
		) => if a.value != b.value { b.value - a.value } else { a.key.compare(b.key) }
	).slice(0, 10).get() {
		print(f"{e.key} {e.value}")
	}
}
