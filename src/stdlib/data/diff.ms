/*
Compares text by edit distance, similarity, closest candidate, or a unified line diff.
Strings are compared by Unicode scalar and lines by exact equality.
`diff.edit_distance("kitten", "sitting")` is `3`.
*/

// Returns the number of single-scalar insertions, deletions and substitutions that turn
// `left` into `right` (Levenshtein distance). Example:
// `edit_distance("kitten", "sitting")` is `3`; equal strings give 0.
export fn edit_distance(left, right String) UInt {
	if left == right { return 0 }

	a := left.scalar_values()
	b := right.scalar_values()
	if a.length() < b.length() { return distance_scalars(b, a) }

	return distance_scalars(a, b)
}

fn zeros(count UInt) List[UInt] {
	var one List[UInt] = [0]
	return one.repeated(count)
}

fn distance_scalars(a, b List[Int]) UInt {
	cols := b.length()
	if cols == 0 { return a.length() }

	var previous List[UInt] = (0..cols + 1).map(j => j)
	var current = zeros(cols + 1)

	for i in 1..a.length() + 1 {
		ai := a[i - 1]
		current.set(0, i)

		var left_cell = i

		for j in 1..cols + 1 {
			var cost UInt = 1
			if ai == b[j - 1] { cost = 0 }

			best := (previous[j] + 1).min((left_cell + 1).min(previous[j - 1] + cost))
			current.set(j, best)
			left_cell = best
		}

		swap := previous
		previous = current
		current = swap
	}

	return previous[cols]
}

// Returns the length of the longest common subsequence of two scalar lists.
fn common_length(a, b List[Int]) UInt {
	cols := b.length()
	if cols == 0 { return 0 }

	var previous = zeros(cols + 1)
	var current = zeros(cols + 1)

	for i in 1..a.length() + 1 {
		ai := a[i - 1]
		current.set(0, 0)

		var left_cell UInt = 0

		for j in 1..cols + 1 {
			var best = previous[j].max(left_cell)
			if ai == b[j - 1] { best = previous[j - 1] + 1 }
			current.set(j, best)
			left_cell = best
		}

		swap := previous
		previous = current
		current = swap
	}

	return previous[cols]
}

/*
Returns how alike two strings are, from 0.0 (nothing shared) to 1.0 (equal): twice the length of their longest common subsequence of scalars, divided by the total length.
Two empty strings give 1.0. Use `close_matches` to rank a list of candidates by this score.
Example: `similarity_ratio("abcd", "abd")` is about `0.857`.
*/
export fn similarity_ratio(left, right String) Float {
	if left == right { return 1.0 }

	a := left.scalar_values()
	b := right.scalar_values()
	total := a.length() + b.length()
	if total == 0 { return 1.0 }

	shared := if a.length() < b.length() {
		common_length(b, a)
	} else {
		common_length(a, b)
	}
	return 2.0 * (shared.to_int() or 0).to_float() / (total.to_int() or 0).to_float()
}

// A candidate string with its similarity to the word searched for.
type Scored {
	text String
	score Float
}

// Settings for `close_matches`.
export type CloseMatchesOptions {
	// Maximum candidates returned; zero returns none.
	limit UInt = 3
	// Minimum `similarity_ratio` from 0.0 to 1.0; at or below 0.0 keeps every candidate
	// and above 1.0 keeps none.
	cutoff Float = 0.6
}

/*
Returns up to `options.limit` candidates whose `similarity_ratio` with `word` is at least `options.cutoff`, best match first; ties keep the candidates' order.
Example: `close_matches("appel", ["ape", "apple", "peach"], CloseMatchesOptions(limit: 2))` is `["apple", "ape"]`.
*/
export fn close_matches(
	word String, candidates List[String],
	options CloseMatchesOptions = CloseMatchesOptions()
) List[String] {
	limit := options.limit
	cutoff := options.cutoff
	var scored List[Scored] = []

	for candidate in candidates {
		score := similarity_ratio(word, candidate)
		if score >= cutoff {
			scored.append(Scored(text: candidate.clone(), score: score))
		}
	}

	ranked := scored.sorted((a, b) => compare_scores(a.score, b.score))
	return ranked.take(limit).map(s => s.text.clone())
}

fn compare_scores(left, right Float) Int {
	if left > right { return -1 }
	if left < right { return 1 }

	return 0
}

// One step of a line diff: a line kept (0), removed from the old text (1) or added in
// the new text (2).
type Step {
	kind Int
	text String
	// Lines of the old text consumed before this step.
	old_at UInt
	// Lines of the new text consumed before this step.
	new_at UInt
}

// Walks the longest common subsequence table to list the steps that turn `old` into
// `new`, deletions before insertions within a change.
fn middle_steps(old, new List[String], shift UInt) List[Step] {
	var table = (0..old.length() + 1).map(_row => zeros(new.length() + 1))
	var i = old.length()

	while i > 0 {
		i -= 1

		var j = new.length()

		while j > 0 {
			j -= 1

			if old[i] == new[j] {
				table[i].set(j, table[i + 1][j + 1] + 1)
			} else {
				table[i].set(j, table[i + 1][j].max(table[i][j + 1]))
			}
		}
	}

	var steps List[Step] = []
	var a UInt = 0
	var b UInt = 0

	while a < old.length() or b < new.length() {
		if a < old.length() and b < new.length() and old[a] == new[b] {
			steps.append(Step(
				kind: 0, text: old[a].clone(), old_at: a + shift, new_at: b + shift
			))
			a += 1
			b += 1
		} else if (
			a < old.length()
			and (b == new.length() or table[a + 1][b] >= table[a][b + 1])
		) {
			steps.append(Step(
				kind: 1, text: old[a].clone(), old_at: a + shift, new_at: b + shift
			))
			a += 1
		} else {
			steps.append(Step(
				kind: 2, text: new[b].clone(), old_at: a + shift, new_at: b + shift
			))
			b += 1
		}
	}

	return steps
}

// Lists the steps that turn `old` into `new`. Matches common leading and trailing lines
// directly, so only the differing middle pays for the quadratic table.
fn line_steps(old, new List[String]) List[Step] {
	var head UInt = 0
	while head < old.length() and head < new.length() and old[head] == new[head] {
		head += 1
	}

	var tail UInt = 0
	while (
		tail < old.length() - head and tail < new.length() - head
		and old[old.length() - 1 - tail] == new[new.length() - 1 - tail]
	) {
		tail += 1
	}

	var steps = (0..head).map(
		i => Step(kind: 0, text: old[i].clone(), old_at: i, new_at: i)
	)
	var old_middle List[String] = []
	var new_middle List[String] = []
	for i in head..old.length() - tail {
		old_middle.append(old[i].clone())
	}
	for i in head..new.length() - tail {
		new_middle.append(new[i].clone())
	}
	steps.extend(middle_steps(old_middle, new_middle, head))

	for i in 0..tail {
		at := old.length() - tail + i
		other := new.length() - tail + i
		steps.append(Step(kind: 0, text: old[at].clone(), old_at: at, new_at: other))
	}

	return steps
}

// Formats a hunk range like unified diff: the 1-based start and length, with an empty
// range counted from the line before it.
fn hunk_range(start, length UInt) String {
	if length == 1 { return f"{start + 1}" }
	if length == 0 { return f"{start},0" }

	return f"{start + 1},{length}"
}

// Settings for `unified_diff`.
export type UnifiedDiffOptions {
	// Unchanged lines kept around each change.
	context UInt = 3
	// Label of the `---` header.
	old_name String = "a"
	// Label of the `+++` header.
	new_name String = "b"
}

/*
Compares two lists of lines and returns the differences in unified diff format, or an empty string when the lists are equal.
Input lines carry no trailing newline. Each output line, including the last, ends with "\n".
Example: `unified_diff(["a", "b"], ["a", "c"], UnifiedDiffOptions(context: 1))` is `"--- a\n+++ b\n@@ -1,2 +1,2 @@\n a\n-b\n+c\n"`.
*/
export fn unified_diff(
	old, new List[String], options UnifiedDiffOptions = UnifiedDiffOptions()
) String {
	context := options.context
	old_name := options.old_name
	new_name := options.new_name
	steps := line_steps(old, new)
	var keep = [false].repeated(steps.length())
	var any_change = false

	for i in 0..steps.length() {
		if steps[i].kind != 0 {
			any_change = true

			var from UInt = 0
			if i > context { from = i - context }

			to := i + context.min(steps.length() - 1 - i)

			// Windows move right: the first marked position joins the prior window.
			var j = to + 1

			while j > from and not keep[j - 1] {
				keep.set(j - 1, true)
				j -= 1
			}
		}
	}

	if not any_change { return "" }

	var out = ""
	out += f"--- {old_name}\n+++ {new_name}\n"

	var i UInt = 0

	while i < steps.length() {
		if not keep[i] {
			i += 1
			continue
		}

		var end = i
		while end < steps.length() and keep[end] {
			end += 1
		}

		var old_length UInt = 0
		var new_length UInt = 0

		for j in i..end {
			if steps[j].kind != 2 {
				old_length += 1
			}
			if steps[j].kind != 1 {
				new_length += 1
			}
		}

		out += f"@@ -{hunk_range(steps[i].old_at, old_length)} +{hunk_range(steps[i].new_at, new_length)} @@\n"

		for j in i..end {
			var mark = " "

			if steps[j].kind == 1 {
				mark = "-"
			} else if steps[j].kind == 2 {
				mark = "+"
			}

			out += f"{mark}{steps[j].text}\n"
		}

		i = end
	}

	return out
}
