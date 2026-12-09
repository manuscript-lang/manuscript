// conform: tags=maps,strings,tier-core
// conform: phase=run
import print from "@std/core.ms"

// Lookups in a `Map[String, V]` must agree for keys stored in the string's own words
// (up to fifteen bytes), keys of 16 to 32 bytes, and longer ones, across growth and
// removal.
fn main() Int {
	words := [
		"a", "bb", "hello world", "x".repeat(14), "y".repeat(15), "z".repeat(16),
		"q".repeat(17), "w".repeat(31), "e".repeat(32), "r".repeat(33), "t".repeat(100),
		"", "é", "日本語"
	]
	var counts Map[String, Int] = {}
	var seen Map[String, Bool] = {}
	i_end UInt := 5000

	for i in 0..i_end {
		w := words[i % words.length()] + (i % 37).to_string()
		counts.update(w, 0, c => c + 1)
		seen[w] = i % 2 == 0
	}

	var total = 0

	for w in words {
		for j in 0..40 {
			k := w + j.to_string()
			if counts.contains(k) { total += counts.get_or(k, 0) }
			if seen.get_or(k, false) { total += 1 }
		}
	}

	for j in 0..40 { counts.remove(words[3] + j.to_string()) }
	print(
		f"{total} {counts.length()} {counts.contains(words[3] + "1")} {counts.get_or(words[10] + "5", -1)} {counts.get_or("nope", -1)}"
	)
	return 0
}
