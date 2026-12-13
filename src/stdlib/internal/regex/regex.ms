// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	RegexSpan from "@std/regex.ms",

	ms_regex_compile, ms_regex_copy_slots, ms_regex_exec, ms_regex_group_name,
	ms_regex_offset, ms_regex_scratch_put, ms_regex_scratch_take,
	ms_regex_slots from "@std/internal/abi/data.ms",
	MsRegexFailure, RegexOwner, RegexScratch from "@std/internal/abi/types.ms",
	column_of, duplicate_name, screen_pattern, unclosed_class,
	unclosed_group from "@std/internal/regex/screen.ms",
	I64_MAX, NO_POS, limit_exceeded from "@std/internal/runtime/errors.ms",
)

RE_PATTERN_MAX UInt := 1048576
BUILD_BACKREFERENCE := -2

fn data_error(why &String, col UInt) Error {
	return Error(f"invalid data: {why} at column {col}", kind: "EBADMSG")
}

// Maps a compile failure to the dialect's error, with the column of the cause.
fn compile_failure(pat &Bytes, built &MsRegexFailure) Error {
	if built.code == BUILD_BACKREFERENCE {
		return data_error("back-references and subroutine calls are not supported", 1)
	}
	if built.code == 114 {
		return data_error("unclosed group", column_of(pat, unclosed_group(pat)))
	}
	if built.code == 143 {
		return data_error(
			"duplicate capture group name", column_of(pat, duplicate_name(pat))
		)
	}
	if built.code == 106 {
		return data_error(
			"unclosed character class", column_of(pat, unclosed_class(pat))
		)
	}

	return data_error(built.message, column_of(pat, built.offset.to_uint64() or 0))
}

export fn re_compile(pattern &String) Ptr[RegexOwner]?! {
	pat := pattern.view_bytes()
	if pat.length() > RE_PATTERN_MAX {
		return error(data_error("pattern is too long", 1))
	}

	screen := screen_pattern(pat)
	if screen.why != "" {
		return error(data_error(screen.why, column_of(pat, screen.at)))
	}

	var failure = MsRegexFailure(code: 0, offset: 0, message: "")
	made := ms_regex_compile(pat, failure)
	if made.is_ok() { return made }

	return error(compile_failure(pat, failure))
}

// The matching half of the PCRE2 binding: the shared state behind a compiled `Regex`,
// the cached match-data guard, the empty-match-aware scan step, and the error and
// budget helpers every public operation uses.

export type MatchScratch {
	owner Ptr[RegexOwner]?
	data Ptr[RegexScratch]?
}

fn move MatchScratch.drop() Void {
	ms_regex_scratch_put(self.owner, self.data)
}

export fn ms_regex_scratch(re Ptr[RegexOwner]?) MatchScratch {
	return MatchScratch(owner: re, data: ms_regex_scratch_take(re))
}

export fn ms_re_has_match(re Ptr[RegexOwner]?, raw &Bytes) Int {
	scratch := ms_regex_scratch(re)
	return ms_regex_exec(re, scratch.data, raw, 0)
}

export fn new_scan() Scan {
	return Scan(pos: 0, prev_end: NO_POS, s: 0, e: 0)
}

fn char_end(raw &Bytes, pos UInt) UInt {
	len := raw.length()
	var step UInt = 1
	while pos + step < len and (raw.get(pos + step).to_int() & 0xC0) == 0x80 {
		step += 1
	}
	return pos + step
}

// The iteration state of one scan over a subject: where the next search starts, where
// the previous match ended, and the span of the match `step` last returned.
export type Scan {
	pos, prev_end, s, e UInt
}

// Advances to the next accepted match: 1 (span in `s`, `e`), 0 (none left), or a
// negative engine status. An empty match directly after the previous match is skipped.
fn var Scan.step(re Ptr[RegexOwner]?, data &MatchScratch, raw &Bytes) Int {
	len := raw.length()

	while self.pos <= len {
		rc := ms_regex_exec(re, data.data, raw, self.pos)
		if rc != 1 { return rc }

		s := ms_regex_offset(data.data, 0)
		e := ms_regex_offset(data.data, 1)
		accept := e != self.pos or s != self.prev_end
		self.pos = if e == self.pos { char_end(raw, self.pos) } else { e }
		self.prev_end = e

		if accept {
			self.s = s
			self.e = e
			return 1
		}
	}

	return 0
}

export fn engine_error[T](rc Int) T! {
	if rc == -1 { return error(limit_exceeded()) }
	return error(Error("regex match failed", kind: "EIO"))
}

export fn budget_of(max UInt?) UInt {
	v := max
	if v != null { return v }

	return I64_MAX
}

// A zero budget accepts only a subject with no match at all.
export fn zero_budget(re Ptr[RegexOwner]?, raw &Bytes) Void! {
	if ms_re_has_match(re, raw) != 0 { return error(limit_exceeded()) }
}

// Matching, captures, spans, and split over a compiled `Regex`. Compilation lives in
// `regex/compile.ms` and replacement in `regex/replace.ms`.

export fn re_matches(re Ptr[RegexOwner]?, text &String) Bool {
	return ms_re_has_match(re, text.view_bytes()) == 1
}

export fn re_find_span(re Ptr[RegexOwner]?, text &String) RegexSpan? {
	raw := text.view_bytes()
	data := ms_regex_scratch(re)
	var sc = new_scan()
	if sc.step(re, data, raw) == 1 { return RegexSpan(sc.s, sc.e) }

	return null
}

export fn re_find_all(
	re Ptr[RegexOwner]?, text &String, max_matches UInt?
) List[String]! {
	limit := budget_of(max_matches)
	raw := text.view_bytes()

	if limit == 0 {
		zero_budget(re, raw)?
		return ok([])
	}

	data := ms_regex_scratch(re)
	var out List[String] = []
	var sc = new_scan()

	while true {
		rc := sc.step(re, data, raw)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if out.length() == limit { return error(limit_exceeded()) }

		out.append(text.slice(sc.s, sc.e))
	}

	return ok(out)
}

export fn re_find_all_spans(
	re Ptr[RegexOwner]?, text &String, max_matches UInt?
) List[RegexSpan]! {
	limit := budget_of(max_matches)
	raw := text.view_bytes()

	if limit == 0 {
		zero_budget(re, raw)?
		return ok([])
	}

	data := ms_regex_scratch(re)
	var out List[RegexSpan] = []
	var sc = new_scan()

	while true {
		rc := sc.step(re, data, raw)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if out.length() == limit { return error(limit_exceeded()) }

		out.append(RegexSpan(sc.s, sc.e))
	}

	return ok(out)
}

export fn re_split(re Ptr[RegexOwner]?, text &String, max_pieces UInt?) List[String]! {
	has_max := max_pieces != null
	raw_limit := budget_of(max_pieces)
	if has_max and raw_limit == 0 { return error(limit_exceeded()) }

	match_limit := if has_max { raw_limit - 1 } else { I64_MAX }
	raw := text.view_bytes()
	data := ms_regex_scratch(re)
	var out List[String] = []
	var sc = new_scan()
	var piece_start UInt = 0

	while true {
		rc := sc.step(re, data, raw)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if out.length() == match_limit { return error(limit_exceeded()) }

		out.append(text.slice(piece_start, sc.s))
		piece_start = sc.e
	}

	out.append(text.slice(piece_start, raw.length()))
	return ok(out)
}

// `count` zero slots.
fn zeros(count UInt) List[UInt] {
	var one List[UInt] = [0]
	return one.repeated(count)
}

// The text of groups `first..pair_count` in `slots`; a group that did not take part
// is "".
fn group_texts(text &String, slots &List[UInt], first, pair_count UInt) List[String] {
	var out = List[String](reserve: pair_count - first)

	for g in first..pair_count {
		gs := slots[g * 2]
		ge := slots[g * 2 + 1]
		out.append(if gs == NO_POS { "" } else { text.slice(gs, ge) })
	}

	return out
}

export fn re_captures(re Ptr[RegexOwner]?, text &String) List[String] {
	raw := text.view_bytes()
	data := ms_regex_scratch(re)
	var sc = new_scan()
	if sc.step(re, data, raw) != 1 { return [] }

	pair_count := ms_regex_slots(re)
	var slots = zeros(pair_count * 2)
	ms_regex_copy_slots(data.data, slots)
	return group_texts(text, slots, 0, pair_count)
}

export fn re_captures_all(
	re Ptr[RegexOwner]?, text &String, max_matches UInt?
) List[List[String]]! {
	limit := budget_of(max_matches)
	raw := text.view_bytes()

	if limit == 0 {
		zero_budget(re, raw)?
		return ok([])
	}

	data := ms_regex_scratch(re)
	pair_count := ms_regex_slots(re)
	var slots = zeros(pair_count * 2)
	var out List[List[String]] = []
	var sc = new_scan()

	while true {
		rc := sc.step(re, data, raw)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if out.length() == limit { return error(limit_exceeded()) }

		ms_regex_copy_slots(data.data, slots)
		out.append(group_texts(text, slots, 0, pair_count))
	}

	return ok(out)
}

export fn re_named_capture_pairs(re Ptr[RegexOwner]?, text &String) List[String] {
	raw := text.view_bytes()
	data := ms_regex_scratch(re)
	var sc = new_scan()
	if sc.step(re, data, raw) != 1 { return [] }

	pair_count := ms_regex_slots(re)
	var slots = zeros(pair_count * 2)
	ms_regex_copy_slots(data.data, slots)

	var out List[String] = []

	for g in 1..pair_count {
		gs := slots[g * 2]
		ge := slots[g * 2 + 1]
		if gs == NO_POS { continue }

		name := ms_regex_group_name(re, g)
		if name.is_empty() { continue }

		out.append(name)
		out.append(text.slice(gs, ge))
	}

	return out
}

// The spans of the slot pairs in `slots`: a group that did not take part is null.
fn span_slots(slots &List[UInt], pair_count UInt) List[RegexSpan?] {
	var out = List[RegexSpan?](reserve: pair_count)

	for g in 0..pair_count {
		if slots[g * 2] == NO_POS {
			out.append(null)
		} else {
			out.append(RegexSpan(slots[g * 2], slots[g * 2 + 1]))
		}
	}

	return out
}

export fn re_capture_spans(
	re Ptr[RegexOwner]?, text &String, max_captures UInt?
) List[RegexSpan?]?! {
	limit := budget_of(max_captures)
	pair_count := ms_regex_slots(re)
	raw := text.view_bytes()

	if pair_count > limit {
		zero_budget(re, raw)?
		return ok(null)
	}

	data := ms_regex_scratch(re)
	var sc = new_scan()
	rc := sc.step(re, data, raw)
	if rc == 0 { return ok(null) }
	if rc < 0 { return engine_error(rc) }

	var slots = zeros(pair_count * 2)
	ms_regex_copy_slots(data.data, slots)
	return ok(span_slots(slots, pair_count))
}

// The match and capture budgets of `re_capture_all_spans` and what they have used.
type SpanBudget {
	max_matches, max_captures, matches, used UInt
}

// Charges one match of `pair_count` slots; false when either budget would be exceeded.
fn var SpanBudget.charge(pair_count UInt) Bool {
	if self.matches == self.max_matches { return false }
	if pair_count > self.max_captures - self.used { return false }

	self.matches += 1
	self.used += pair_count
	return true
}

export fn re_capture_all_spans(
	re Ptr[RegexOwner]?, text &String, max_matches, max_captures UInt?
) List[List[RegexSpan?]]! {
	pair_count := ms_regex_slots(re)
	raw := text.view_bytes()
	var budget = SpanBudget(
		max_matches: budget_of(max_matches), max_captures: budget_of(max_captures),
		matches: 0, used: 0
	)

	if budget.max_matches == 0 or pair_count > budget.max_captures {
		zero_budget(re, raw)?
		return ok([])
	}

	data := ms_regex_scratch(re)
	return collect_spans(re, data, raw, pair_count, budget)
}

// The capture spans of every match, within `budget`.
fn collect_spans(
	re Ptr[RegexOwner]?, data &MatchScratch, raw &Bytes, pair_count UInt,
	var budget &SpanBudget
) List[List[RegexSpan?]]! {
	var slots = zeros(pair_count * 2)
	var out List[List[RegexSpan?]] = []
	var sc = new_scan()

	while true {
		rc := sc.step(re, data, raw)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if not budget.charge(pair_count) { return error(limit_exceeded()) }

		ms_regex_copy_slots(data.data, slots)
		out.append(span_slots(slots, pair_count))
	}

	return ok(out)
}
