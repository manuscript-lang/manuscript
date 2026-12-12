import (
	Bytes from "@std/bytes.ms",

	expand_braces,
	has_nul_byte,
	slash_bytes,
	slice_bytes from "@std/internal/path/glob_brace.ms",
	Frame,
	Positions,
	matches_whole,
	positions_new from "@std/internal/path/glob_match.ms",
	GlobSeq, decode_chars, parse_sequence from "@std/internal/path/glob_syntax.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
)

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
	double_star := len == 2 and text[0] == 42 and text[1] == 42
	leading_dot := len != 0 and text[0] == 46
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
		if i != len and text[i] != 47 { continue }

		segments.append(parse_segment(slice_bytes(text, start, i))?)
		start = i + 1
	}

	return ok(GlobAlternative(segments: segments))
}

// Compiles a glob pattern under the chosen dialect's separator rules.
export fn compile_glob_raw(windows Bool, pattern &String) CompiledGlob! {
	if (
		pattern.view_bytes().length() > MAX_PATTERN_BYTES
		or has_nul_byte(pattern.view_bytes())
	) {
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
	if has_nul_byte(path.view_bytes()) { return error(invalid_input()) }

	normalized := slash_bytes(path, compiled.windows)
	parts := split_segments(normalized)
	for alternative in compiled.alternatives {
		if match_alternative(parts, alternative) { return ok(true) }
	}
	return ok(false)
}
