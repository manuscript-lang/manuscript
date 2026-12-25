import (
	Bytes from "@std/bytes.ms",
	BitSet from "@std/collections/bitset.ms",

	AtomKind, GlobAtom, GlobSeq, GroupKind, decode_chars, expand_braces, parse_sequence,
	slash_bytes, slice_bytes from "@std/internal/path/glob_syntax.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
	has_nul from "@std/internal/text/ascii.ms",
)

// A matched slice of the decoded path: `len` characters from index `start`.
type Frame {
	start, len UInt
}

fn class_matches(atom &GlobAtom, c Int) Bool {
	return atom.ranges.any(r => r.low <= c and c <= r.high) != atom.negated
}

fn step_character(
	chars &List[Int], frame &Frame, atom &GlobAtom, from &BitSet, var next &BitSet
) Void {
	var pos UInt = 0

	while pos < frame.len {
		at := from.next(pos)
		if at == null or at >= frame.len { break }

		c := chars[frame.start + at]
		accepted := (
			atom.kind == AtomKind.Any
			or (atom.kind == AtomKind.Literal and c == atom.literal)
			or (atom.kind == AtomKind.Class and class_matches(atom, c))
		)
		if accepted { void next.add(at + 1) }
		pos = at + 1
	}
}

type GroupMemo {
	frame Frame
	stride UInt
	entries List[BitSet?]
}

fn new_group_memo(frame &Frame, group_count UInt) GroupMemo {
	stride := frame.len + 1
	total := group_count * stride
	var entries = List[BitSet?](reserve: total)

	for i in 0..total {
		void i
		entries.append(null)
	}

	return GroupMemo(frame: frame.clone(), stride: stride, entries: entries)
}

type RepeatState {
	seen, pending BitSet
}

fn var RepeatState.push_set(bits &BitSet, var next &BitSet) Void {
	var pos UInt = 0

	while true {
		e := bits.next(pos)
		if e == null { break }

		void next.add(e)

		if not self.seen.contains(e) {
			void self.seen.add(e)
			void self.pending.add(e)
		}

		pos = e + 1
	}
}

type GroupStep {
	at UInt
	accepted BitSet
}

fn GroupStep.repeat(
	chars &List[Int], atom &GlobAtom, var memo &GroupMemo, var next &BitSet
) Void {
	var state = RepeatState(seen: BitSet(), pending: BitSet())
	void state.seen.add(self.at)
	state.push_set(self.accepted, next)

	while true {
		first := state.pending.next(0)
		if first == null { break }

		pos := first
		state.pending.remove(pos)

		reached := group_accepted(chars, atom, pos, memo)
		state.push_set(reached, next)
	}
}

fn GroupStep.apply(
	chars &List[Int], atom &GlobAtom, var memo &GroupMemo, var next &BitSet
) Void {
	if atom.group_kind == GroupKind.Not {
		for e in self.at..(memo.frame.len + 1) {
			if not self.accepted.contains(e) { void next.add(e) }
		}
		return
	}

	next = next.union(self.accepted)
	if atom.group_kind == GroupKind.Optional or atom.group_kind == GroupKind.ZeroOrMore {
		void next.add(self.at)
	}
	if atom.group_kind == GroupKind.OneOrMore or atom.group_kind == GroupKind.ZeroOrMore {
		self.repeat(chars, atom, memo, next)
	}
}

fn group_accepted(
	chars &List[Int], atom &GlobAtom, at UInt, var memo &GroupMemo
) BitSet {
	slot := atom.group_id * memo.stride + at
	cached := memo.entries[slot]
	if cached != null { return cached.clone() }

	var accepted = BitSet()
	for alt in atom.alternatives {
		accepted = accepted.union(seq_ends(chars, alt, at, memo))
	}
	memo.entries[slot] = accepted.clone()
	return accepted
}

fn step_group(
	chars &List[Int], atom &GlobAtom, from &BitSet, var memo &GroupMemo,
	var next &BitSet
) Void {
	var pos UInt = 0

	while pos <= memo.frame.len {
		at := from.next(pos)
		if at == null or at > memo.frame.len { break }

		step := GroupStep(at: at, accepted: group_accepted(chars, atom, at, memo))
		step.apply(chars, atom, memo, next)
		pos = at + 1
	}
}

fn step_star(len UInt, from &BitSet, var next &BitSet) Void {
	first := from.next(0)
	if first == null { return }

	for at in first..(len + 1) {
		void next.add(at)
	}
}

fn step_atom(
	chars &List[Int], atom &GlobAtom, from &BitSet, var memo &GroupMemo,
	var next &BitSet
) Void {
	match atom.kind {
		Star => step_star(memo.frame.len, from, next)
		Group => step_group(chars, atom, from, memo, next)
		Any => step_character(chars, memo.frame, atom, from, next)
		Class => step_character(chars, memo.frame, atom, from, next)
		Literal => step_character(chars, memo.frame, atom, from, next)
	}
}

fn seq_ends(chars &List[Int], seq &GlobSeq, from_pos UInt, var memo &GroupMemo) BitSet {
	var cur = BitSet()
	void cur.add(from_pos)

	for atom in seq.atoms {
		if cur.next(0) == null { break }

		var next = BitSet()
		step_atom(chars, atom, cur, memo, next)
		cur = next
	}

	return cur
}

fn matches_whole(chars &List[Int], frame &Frame, seq &GlobSeq) Bool {
	var memo = new_group_memo(frame, seq.group_count)
	return seq_ends(chars, seq, 0, memo).contains(frame.len)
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
	var alternatives = List[GlobAlternative](reserve: expanded.length())
	for item in expanded {
		alternatives.append(parse_alternative(item)?)
	}
	return ok(CompiledGlob(windows: windows, alternatives: alternatives))
}

type PathSegments {
	chars List[Int]
	// Where each `/`-separated segment sits in `chars`.
	frames List[Frame]
}

fn split_segments(text &Bytes) PathSegments {
	chars := decode_chars(text)
	var frames = List[Frame]()
	var start UInt = 0

	for i in 0..chars.length() {
		if chars[i] == 47 {
			frames.append(Frame(start: start, len: i - start))
			start = i + 1
		}
	}

	frames.append(Frame(start: start, len: chars.length() - start))
	return PathSegments(chars: chars, frames: frames)
}

fn part_is_dotted(parts &PathSegments, j UInt) Bool {
	frame := parts.frames[j - 1]
	return frame.len > 0 and parts.chars[frame.start] == 46
}

fn step_double_star(parts &PathSegments, previous &BitSet, var next &BitSet) Void {
	n := parts.frames.length()
	if previous.contains(0) { void next.add(0) }
	for j in 1..(n + 1) {
		if (
			previous.contains(j)
			or (next.contains(j - 1) and not part_is_dotted(parts, j))
		) {
			void next.add(j)
		}
	}
}

fn segment_matches(
	parts &PathSegments, segment &GlobSegment, previous &BitSet, j UInt
) Bool {
	if not previous.contains(j - 1) { return false }
	if part_is_dotted(parts, j) and not segment.leading_dot { return false }

	return matches_whole(parts.chars, parts.frames[j - 1], segment.seq)
}

fn step_segment(
	parts &PathSegments, segment &GlobSegment, previous &BitSet, var next &BitSet
) Void {
	if segment.double_star {
		step_double_star(parts, previous, next)
		return
	}

	for j in 1..(parts.frames.length() + 1) {
		if segment_matches(parts, segment, previous, j) {
			void next.add(j)
		}
	}
}

fn match_alternative(parts &PathSegments, alternative &GlobAlternative) Bool {
	var cur = BitSet()
	void cur.add(0)

	for segment in alternative.segments {
		var next = BitSet()
		step_segment(parts, segment, cur, next)
		cur = next
	}

	return cur.contains(parts.frames.length())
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
