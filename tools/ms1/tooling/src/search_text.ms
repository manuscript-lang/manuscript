// Text helpers of `ms search`: whitespace folding, loose matching and name ranking
// (src/tooling/search_text.c, src/cli/search_symbol_command.c).
import min from "@std/math/math.ms"

// `text` with every run of whitespace written as one space and the ends trimmed.
export fn one_spaced(text &String) String {
	spaced := text.replace("\t", " ").replace("\n", " ").replace("\r", " ")
	return spaced.split(" ").filter(word => not word.is_empty()).join(" ")
}

// Whether the bytes of `needle` appear in `haystack` in order, not necessarily next to
// each other.
export fn is_subsequence(needle, haystack &String) Bool {
	n := needle.view_bytes()
	h := haystack.view_bytes()
	var i = 0
	for byte in h.values() {
		if i < n.length().to_int_wrapping() and n[i] == byte { i += 1 }
	}
	return i == n.length().to_int_wrapping()
}

// The edit distance of `a` and `b` (insert, delete, replace, swap of neighbors);
// `limit + 1` when the lengths already differ by more than `limit`.
export fn edit_distance(a, b &String, limit Int) Int {
	x := a.view_bytes()
	y := b.view_bytes()
	diff := if x.length() > y.length() { x.length() - y.length() } else { y.length() - x.length() }
	if diff.to_int_wrapping() > limit { return limit + 1 }

	cols := y.length() + 1
	var d = (0..(x.length() + 1) * cols).map(cell => cell * 0)
	for i in 0..x.length() + 1 {
		d[i * cols] = i
	}
	for j in 0..cols {
		d[j] = j
	}

	for i in 1..x.length() + 1 {
		for j in 1..cols {
			cost := if x[i - 1] != y[j - 1] { 1 } else { 0 }
			var best = min(d[(i - 1) * cols + j] + 1, d[i * cols + j - 1] + 1)
			best = min(
				best,
				(
					d[(i - 1) * cols + j - 1].to_int_wrapping() + cost
				).to_uint64_wrapping(),
			)
			if i > 1 and j > 1 and x[i - 1] == y[j - 2] and x[i - 2] == y[j - 1] {
				best = min(best, d[(i - 2) * cols + j - 2] + 1)
			}
			d[i * cols + j] = best
		}
	}

	return d[x.length() * cols + y.length()].to_int_wrapping()
}

// `text` lowercased without `_`, `.` and spaces.
fn fold(text &String) String {
	return text.replace("_", "").replace(".", "").replace(" ", "").lower()
}

fn prefix_bytes(text &String, n Int) String {
	return text.view_bytes().view(0, n.to_uint64_wrapping()).decode_utf8() or ""
}

fn loose_rank(name, query &String) Int {
	if query.is_empty() { return -1 }
	if name == query { return 0 }
	if name.starts_with(query) { return 1 }
	if name.contains(query) { return 2 }

	nb := name.view_bytes()
	qb := query.view_bytes()
	if (
		qb.length() >= 3 and nb.length() > 0 and nb[0] == qb[0]
		and is_subsequence(query, name)
	) {
		return 3
	}

	if qb.length() >= 5 {
		near := edit_distance(name, query, 2) <= 2
		prefix_near := (
			nb.length() > qb.length()
			and edit_distance(
				prefix_bytes(name, qb.length().to_int_wrapping()), query, 2
			) <= 2
		)
		if near or prefix_near { return 4 }
	}

	return -1
}

// How well a name matches a query: 0 exact, 1 prefix, 2 substring, 3 ordered
// subsequence, 4 near miss; -1 is no match. The last dotted segment of the name is
// ranked too, and the better rank wins.
export fn symbol_name_rank(name, query &String) Int {
	folded := fold(query)
	own := name.split(".").last() or name.clone()
	best := loose_rank(fold(name), folded)
	other := loose_rank(fold(own), folded)
	if other >= 0 and (best < 0 or other < best) { return other }

	return best
}
