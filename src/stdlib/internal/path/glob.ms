import (
	Bytes from "@std/bytes.ms",

	msrt_bits_trailing_zeros from "@std/internal/abi/runtime.ms",
	expand_braces, slash_bytes, slice_bytes from "@std/internal/path/glob_brace.ms",
	AtomKind, GlobAtom, GlobSeq, GroupKind, decode_chars,
	parse_sequence from "@std/internal/path/glob_syntax.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
	has_nul from "@std/internal/text/ascii.ms",
)

export fn positions_new(n UInt) Positions {
	words := n / 64 + 1
	if words <= 2 { return Positions(words: words) }

	var extra = List[Int]()
	var i UInt = 2

	while i < words {
		extra.append(0)
		i += 1
	}

	return Positions(extra: extra, words: words)
}

export type Positions {
	word0, word1 Int = 0
	extra List[Int] = []
	words UInt = 0
}

fn Positions.get_word(w UInt) Int {
	if w == 0 { return self.word0 }
	if w == 1 { return self.word1 }

	return self.extra[w - 2]
}

fn var Positions.set_word(w UInt, value Int) Void {
	if w == 0 {
		self.word0 = value
		return
	}

	if w == 1 {
		self.word1 = value
		return
	}

	self.extra[w - 2] = value
}

fn var Positions.clear() Void {
	self.word0 = 0
	self.word1 = 0
	for i in 0..self.extra.length() {
		self.extra[i] = 0
	}
}

fn var Positions.insert(i UInt) Void {
	w := i / 64

	if w < self.words {
		bit := 1 << ((i % 64).to_int() or 0)
		self.set_word(w, self.get_word(w) | bit)
	}
}

fn var Positions.remove(i UInt) Void {
	w := i / 64

	if w < self.words {
		mask := (1 << ((i % 64).to_int() or 0)) ^ (-1)
		self.set_word(w, self.get_word(w) & mask)
	}
}

fn Positions.has(i UInt) Bool {
	w := i / 64
	if w >= self.words { return false }

	shifted := self.get_word(w) >>> ((i % 64).to_int() or 0)
	return (shifted & 1) == 1
}

fn Positions.first() UInt? {
	if self.word0 != 0 { return msrt_bits_trailing_zeros(self.word0).to_uint64() }
	if self.words > 1 and self.word1 != 0 {
		return (64 + msrt_bits_trailing_zeros(self.word1)).to_uint64()
	}

	for i in 0..self.extra.length() {
		word := self.extra[i]

		if word != 0 {
			zeros := msrt_bits_trailing_zeros(word).to_uint64() or 0
			return (i + 2) * 64 + zeros
		}
	}

	return null
}

fn var Positions.merge(other &Positions) Void {
	if self.words > 0 and other.words > 0 {
		self.word0 = self.word0 | other.word0
	}
	if self.words > 1 and other.words > 1 {
		self.word1 = self.word1 | other.word1
	}

	limit := if self.extra.length() < other.extra.length() {
		self.extra.length()
	} else {
		other.extra.length()
	}
	for i in 0..limit {
		self.extra[i] = self.extra[i] | other.extra[i]
	}
}

fn var Positions.assign(other &Positions) Void {
	self.clear()
	self.merge(other)
}

// A matched slice of the decoded path: `len` characters from index `start`.
export type Frame {
	start, len UInt
}

fn class_matches(atom &GlobAtom, c Int) Bool {
	var inside = false

	for r in atom.ranges {
		if r.low <= c and c <= r.high {
			inside = true
			break
		}
	}

	return inside != atom.negated
}

fn step_character(
	chars &List[Int], frame &Frame, atom &GlobAtom, from &Positions, var next &Positions
) Void {
	for at in 0..frame.len {
		if not from.has(at) { continue }

		c := chars[frame.start + at]
		accepted := (
			atom.kind == AtomKind.Any
			or (atom.kind == AtomKind.Literal and c == atom.literal)
			or (atom.kind == AtomKind.Class and class_matches(atom, c))
		)
		if accepted { next.insert(at + 1) }
	}
}

// Scratch for one group step at position `at`.
type GroupScratch {
	accepted, reached Positions
	at UInt = 0
}

fn group_scratch_new(len UInt) GroupScratch {
	return GroupScratch(accepted: positions_new(len), reached: positions_new(len))
}

type RepeatState {
	seen, pending, reached Positions
	pos UInt = 0
}

fn var RepeatState.push(e UInt) Void {
	if self.seen.has(e) { return }

	self.seen.insert(e)
	self.pending.insert(e)
}

fn repeat_alternative(
	chars &List[Int], frame &Frame, alt &GlobSeq, var state &RepeatState,
	var next &Positions
) Void {
	state.reached.clear()
	seq_ends(chars, frame, alt, state.pos, state.reached)

	for e in 0..(frame.len + 1) {
		if not state.reached.has(e) { continue }

		next.insert(e)
		state.push(e)
	}
}

fn repeat_group(
	chars &List[Int], frame &Frame, atom &GlobAtom, scratch &GroupScratch,
	var next &Positions
) Void {
	n := frame.len
	var state = RepeatState(
		seen: positions_new(n), pending: positions_new(n), reached: positions_new(n)
	)
	state.seen.insert(scratch.at)
	for e in 0..(n + 1) {
		if scratch.accepted.has(e) { state.push(e) }
	}

	while true {
		first := state.pending.first()
		if first == null { break }

		state.pos = first
		state.pending.remove(state.pos)
		for alt in atom.alternatives {
			repeat_alternative(chars, frame, alt, state, next)
		}
	}
}

fn group_accepted(
	chars &List[Int], frame &Frame, atom &GlobAtom, var scratch &GroupScratch
) Void {
	scratch.accepted.clear()

	for alt in atom.alternatives {
		scratch.reached.clear()
		seq_ends(chars, frame, alt, scratch.at, scratch.reached)
		scratch.accepted.merge(scratch.reached)
	}
}

fn apply_group(
	chars &List[Int], frame &Frame, atom &GlobAtom, scratch &GroupScratch,
	var next &Positions
) Void {
	if atom.group_kind == GroupKind.Not {
		for e in scratch.at..(frame.len + 1) {
			if not scratch.accepted.has(e) { next.insert(e) }
		}
		return
	}

	next.merge(scratch.accepted)
	if atom.group_kind == GroupKind.Optional or atom.group_kind == GroupKind.ZeroOrMore {
		next.insert(scratch.at)
	}
	if atom.group_kind == GroupKind.OneOrMore or atom.group_kind == GroupKind.ZeroOrMore {
		repeat_group(chars, frame, atom, scratch, next)
	}
}

fn step_group(
	chars &List[Int], frame &Frame, atom &GlobAtom, from &Positions, var next &Positions
) Void {
	var scratch = group_scratch_new(frame.len)

	for at in 0..(frame.len + 1) {
		if not from.has(at) { continue }

		scratch.at = at
		group_accepted(chars, frame, atom, scratch)
		apply_group(chars, frame, atom, scratch, next)
	}
}

fn step_star(len UInt, from &Positions, var next &Positions) Void {
	first := from.first()
	if first == null { return }

	for at in first..(len + 1) {
		next.insert(at)
	}
}

fn step_atom(
	chars &List[Int], frame &Frame, atom &GlobAtom, from &Positions, var next &Positions
) Void {
	match atom.kind {
		Star => step_star(frame.len, from, next)
		Group => step_group(chars, frame, atom, from, next)
		Any => step_character(chars, frame, atom, from, next)
		Class => step_character(chars, frame, atom, from, next)
		Literal => step_character(chars, frame, atom, from, next)
	}
}

fn seq_ends(
	chars &List[Int], frame &Frame, seq &GlobSeq, from_pos UInt, var out &Positions
) Void {
	var first = positions_new(frame.len)
	var second = positions_new(frame.len)
	first.insert(from_pos)

	var use_first = true

	for atom in seq.atoms {
		if use_first {
			if first.first() == null { break }

			second.clear()
			step_atom(chars, frame, atom, first, second)
		} else {
			if second.first() == null { break }

			first.clear()
			step_atom(chars, frame, atom, second, first)
		}

		use_first = not use_first
	}

	if use_first {
		out.assign(first)
	} else {
		out.assign(second)
	}
}

export fn matches_whole(chars &List[Int], frame &Frame, seq &GlobSeq) Bool {
	var ends = positions_new(frame.len)
	seq_ends(chars, frame, seq, 0, ends)
	return ends.has(frame.len)
}

MAX_PATTERN_BYTES UInt := 4096

type GlobSegment {
	double_star, leading_dot Bool
	seq GlobSeq
}

type GlobAlternative {
	segments List[GlobSegment]
}

// Compiled form of a glob pattern.
export type CompiledGlob {
	windows Bool
	alternatives List[GlobAlternative]
}

fn parse_segment(text &Bytes) GlobSegment! {
	len := text.length()
	double_star := len == 2 and text[0] == b'*' and text[1] == b'*'
	leading_dot := len != 0 and text[0] == b'.'
	if double_star {
		return ok(
			GlobSegment(
				double_star: true, leading_dot: false, seq: GlobSeq(atoms: [])
			)
		)
	}

	chars := decode_chars(text)
	seq := parse_sequence(chars, 0, chars.length(), 0)?
	return ok(GlobSegment(double_star: false, leading_dot: leading_dot, seq: seq))
}

fn parse_alternative(text &Bytes) GlobAlternative! {
	var segments = List[GlobSegment]()
	var start UInt = 0
	len := text.length()

	for i in 0..(len + 1) {
		if i != len and text[i] != b'/' { continue }

		segments.append(parse_segment(slice_bytes(text, start, i))?)
		start = i + 1
	}

	return ok(GlobAlternative(segments: segments))
}

// Compiles a glob pattern under the chosen dialect's separator rules.
export fn compile_glob_raw(windows Bool, pattern &String) CompiledGlob! {
	if (pattern.view_bytes().length() > MAX_PATTERN_BYTES or has_nul(pattern)) {
		return error(invalid_input())
	}

	slashed := slash_bytes(pattern, windows)
	expanded := expand_braces(slashed, 0)?
	var alternatives = List[GlobAlternative]()
	for item in expanded {
		alternatives.append(parse_alternative(item)?)
	}
	return ok(CompiledGlob(windows: windows, alternatives: alternatives))
}

type PathSegments {
	chars List[Int]
	starts List[UInt]
	ends List[UInt]
}

fn split_segments(text &Bytes) PathSegments {
	chars := decode_chars(text)
	var starts = List[UInt]()
	var ends = List[UInt]()
	var start UInt = 0

	for i in 0..chars.length() {
		if chars[i] == 47 {
			starts.append(start)
			ends.append(i)
			start = i + 1
		}
	}

	starts.append(start)
	ends.append(chars.length())
	return PathSegments(chars: chars, starts: starts, ends: ends)
}

fn part_is_dotted(parts &PathSegments, j UInt) Bool {
	start := parts.starts[j - 1]
	return start < parts.ends[j - 1] and parts.chars[start] == 46
}

fn step_double_star(
	parts &PathSegments, previous &Positions, var next &Positions
) Void {
	n := parts.starts.length()
	if previous.has(0) { next.insert(0) }
	for j in 1..(n + 1) {
		if previous.has(j) or (next.has(j - 1) and not part_is_dotted(parts, j)) {
			next.insert(j)
		}
	}
}

fn segment_matches(
	parts &PathSegments, segment &GlobSegment, previous &Positions, j UInt
) Bool {
	if not previous.has(j - 1) { return false }
	if part_is_dotted(parts, j) and not segment.leading_dot { return false }

	from := parts.starts[j - 1]
	frame := Frame(start: from, len: parts.ends[j - 1] - from)
	return matches_whole(parts.chars, frame, segment.seq)
}

fn step_segment(
	parts &PathSegments, segment &GlobSegment, previous &Positions, var next &Positions
) Void {
	if segment.double_star {
		step_double_star(parts, previous, next)
		return
	}

	for j in 1..(parts.starts.length() + 1) {
		if segment_matches(parts, segment, previous, j) {
			next.insert(j)
		}
	}
}

fn match_alternative(parts &PathSegments, alternative &GlobAlternative) Bool {
	n := parts.starts.length()
	var first = positions_new(n)
	var second = positions_new(n)
	first.insert(0)

	var use_first = true

	for segment in alternative.segments {
		if use_first {
			second.clear()
			step_segment(parts, segment, first, second)
		} else {
			first.clear()
			step_segment(parts, segment, second, first)
		}

		use_first = not use_first
	}

	if use_first { return first.has(n) }

	return second.has(n)
}

// Tests one lexical path against a compiled glob pattern.
export fn match_glob_raw(compiled &CompiledGlob, path &String) Bool! {
	if has_nul(path) { return error(invalid_input()) }

	normalized := slash_bytes(path, compiled.windows)
	parts := split_segments(normalized)
	for alternative in compiled.alternatives {
		if match_alternative(parts, alternative) { return ok(true) }
	}
	return ok(false)
}
