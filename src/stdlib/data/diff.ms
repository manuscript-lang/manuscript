/*
Compares text by edit distance, similarity, closest candidate, or a unified line diff.
Strings are compared by Unicode scalar and lines by exact equality.
`diff.edit_distance("kitten", "sitting")` is `3`.
*/

// Returns the number of single-scalar insertions, deletions and substitutions that turn
// `left` into `right` (Levenshtein distance). Example:
// `edit_distance("kitten", "sitting")` is `3`; equal strings give 0.
export fn edit_distance(left, right &String) UInt {
	if left == right { return 0 }

	a := left.scalar_values()
	b := right.scalar_values()
	if a.length() < b.length() { return distance_scalars(b, a) }

	return distance_scalars(a, b)
}

fn distance_scalars(a, b &List[Int]) UInt {
	cols := b.length()
	if cols == 0 { return a.length() }

	var previous List[UInt] = (0..cols + 1).map(j => j)
	var current List[UInt] = [0].repeated(cols + 1)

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
fn common_length(a, b &List[Int]) UInt {
	cols := b.length()
	if cols == 0 { return 0 }

	var previous List[UInt] = [0].repeated(cols + 1)
	var current List[UInt] = [0].repeated(cols + 1)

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
export fn similarity_ratio(left, right &String) Float {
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
	word &String, candidates &List[String],
	options &CloseMatchesOptions = CloseMatchesOptions()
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

// What a line diff does with one line.
enum StepKind {
	Kept
	Removed
	Added
}

// One step of a line diff.
type Step {
	kind StepKind
	text String
	// Lines of the old text consumed before this step.
	old_at UInt
	// Lines of the new text consumed before this step.
	new_at UInt
}

// The longest-common-subsequence table: `table[i][j]` is the length of the longest
// common subsequence of `old[i..]` and `new[j..]`.
fn lcs_table(old, new &List[String]) List[List[UInt]] {
	var table List[List[UInt]] = (0..old.length() + 1).map(
		_row => [0].repeated(new.length() + 1)
	)

	for row in 0..old.length() {
		i := old.length() - 1 - row

		for col in 0..new.length() {
			j := new.length() - 1 - col
			table[i].set(j, lcs_cell(table, old[i] == new[j], i, j))
		}
	}

	return table
}

// One cell of the table: one more than the diagonal when the lines match, else the
// better neighbor.
fn lcs_cell(table &List[List[UInt]], same Bool, i, j UInt) UInt {
	if same { return table[i + 1][j + 1] + 1 }
	return table[i + 1][j].max(table[i][j + 1])
}

// Walks the longest common subsequence table to list the steps that turn `old` into
// `new`, deletions before insertions within a change.
fn middle_steps(old, new &List[String], shift UInt) List[Step] {
	table := lcs_table(old, new)
	var steps List[Step] = []
	var a UInt = 0
	var b UInt = 0

	while a < old.length() or b < new.length() {
		kind := step_kind(old, new, table, a, b)
		text := if kind == StepKind.Added { new[b].clone() } else { old[a].clone() }
		steps.append(Step(kind: kind, text: text, old_at: a + shift, new_at: b + shift))
		if kind != StepKind.Added { a += 1 }
		if kind != StepKind.Removed { b += 1 }
	}

	return steps
}

// The step at `a`, `b`: keep a matching line, else remove or add,
// whichever keeps the longer common subsequence, preferring deletion.
fn step_kind(old, new &List[String], table &List[List[UInt]], a, b UInt) StepKind {
	if a < old.length() and b < new.length() and old[a] == new[b] {
		return StepKind.Kept
	}

	deletes := (
		a < old.length() and (b == new.length() or table[a + 1][b] >= table[a][b + 1])
	)
	return if deletes { StepKind.Removed } else { StepKind.Added }
}

// Lists the steps that turn `old` into `new`. Matches common leading and trailing lines
// directly, so only the differing middle pays for the quadratic table.
fn line_steps(old, new &List[String]) List[Step] {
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
		i => Step(
			kind: StepKind.Kept, text: old[i].clone(), old_at: i, new_at: i
		)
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
		steps.append(
			Step(
				kind: StepKind.Kept, text: old[at].clone(), old_at: at, new_at: other
			)
		)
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
	old, new &List[String], options &UnifiedDiffOptions = UnifiedDiffOptions()
) String {
	steps := line_steps(old, new)
	if not steps.any(step => step.kind != StepKind.Kept) { return "" }

	keep := kept_steps(steps, options.context)
	var out = f"--- {options.old_name}\n+++ {options.new_name}\n"
	var i UInt = 0

	while i < steps.length() {
		if not keep[i] {
			i += 1
			continue
		}

		var end = i
		while end < steps.length() and keep[end] { end += 1 }
		out += hunk_text(steps, i, end)
		i = end
	}

	return out
}

// Which steps appear in the output: every change and `context` steps around it.
fn kept_steps(steps &List[Step], context UInt) List[Bool] {
	var keep = [false].repeated(steps.length())

	for i in 0..steps.length() {
		if steps[i].kind == StepKind.Kept { continue }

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

	return keep
}

// One hunk: the `@@` header and the lines of `steps[start..end]`.
fn hunk_text(steps &List[Step], start, end UInt) String {
	var old_length UInt = 0
	var new_length UInt = 0

	for j in start..end {
		if steps[j].kind != StepKind.Added { old_length += 1 }
		if steps[j].kind != StepKind.Removed { new_length += 1 }
	}

	var out = f"@@ -{hunk_range(steps[start].old_at, old_length)} +{hunk_range(steps[start].new_at, new_length)} @@\n"
	for j in start..end {
		out += f"{step_mark(steps[j].kind)}{steps[j].text}\n"
	}
	return out
}

fn step_mark(kind StepKind) String {
	if kind == StepKind.Removed { return "-" }
	return if kind == StepKind.Added { "+" } else { " " }
}
