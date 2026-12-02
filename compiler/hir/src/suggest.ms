// Case-insensitive edit-distance suggestion helpers (port of
// src/compiler/check/suggest.c).

fn lower_byte(b UInt8) UInt8 {
	if b >= 65 and b <= 90 { return b + 32 }
	return b
}

// Case-insensitive Levenshtein distance (returns -1 when either string exceeds 64
// bytes).
export fn edit_distance(a, b String) Int {
	ab := a.view_bytes()
	bb := b.view_bytes()
	m := ab.length()
	n := bb.length()
	if m > 64 or n > 64 { return -1 }

	var prev = List[Int]()
	var cur = List[Int]()

	for j in 0..(n + 1) {
		prev.append(j)
		cur.append(0)
	}

	for i in 1..(m + 1) {
		cur[0] = i

		ai := lower_byte(ab.get(i - 1))

		for j in 1..(n + 1) {
			bj := lower_byte(bb.get(j - 1))
			cost := if ai == bj { 0 } else { 1 }
			var best = prev[j] + 1
			if cur[j - 1] + 1 < best { best = cur[j - 1] + 1 }
			if prev[j - 1] + cost < best { best = prev[j - 1] + cost }
			cur[j] = best
		}

		for j in 0..(n + 1) { prev[j] = cur[j] }
	}

	return prev[n]
}

// Returns the closest candidate to `name` within C suggest.c thresholds, or null.
export fn suggest_closest(name String, candidates List[String]) String? {
	nlen := name.length()
	if nlen < 3 { return null }

	var limit = (nlen + 1) / 3
	if limit > 3 { limit = 3 }

	var prefix_limit = (nlen + 2) / 3
	if prefix_limit > 3 { prefix_limit = 3 }

	name_low := name.lower()
	var best String? = null
	var best_dist = 999
	var best_related = false

	for cand in candidates {
		if cand.is_empty() or cand == name { continue }

		cand_low := cand.lower()
		related := name_low.starts_with(cand_low) or cand_low.starts_with(name_low)
		max_d := if related { prefix_limit } else { limit }
		d := edit_distance(name, cand)
		if d < 0 or d > max_d { continue }

		var better = false

		if best == null {
			better = true
		} else if d < best_dist {
			better = true
		} else if d == best_dist {
			if related and not best_related {
				better = true
			} else if related == best_related and cand < (best or "") {
				better = true
			}
		}

		if better {
			best = cand.clone()
			best_dist = d
			best_related = related
		}
	}

	return best
}

// Deduplicates, sorts, and formats up to `limit` names separated by ", ".
export fn suggest_list(names List[String], limit Int) String {
	var unique = List[String]()
	var seen = Map[String, Bool]()

	for n in names {
		if not n.is_empty() and not seen.contains(n) {
			seen[n.clone()] = true
			unique.append(n.clone())
		}
	}

	// Insertion sort (small candidate sets)
	for i in 1..unique.length() {
		key := unique[i].clone()
		var j = i - 1

		while j >= 0 and key < unique[j] {
			unique[j + 1] = unique[j].clone()
			j -= 1
		}

		unique[j + 1] = key
	}

	var shown = unique.length()
	if shown > limit { shown = limit }

	var out = ""

	for i in 0..shown {
		if i > 0 { out = f"{out}, " }
		out = f"{out}{unique[i]}"
	}

	if unique.length() > limit { out = f"{out}, ..." }
	return out
}
