// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Regex, RegexSpan from "@std/regex.ms",

	ms_regex_copy_slots, ms_regex_group_name, ms_regex_scratch,
	ms_regex_slots from "@std/internal/abi/data.ms",
	RegexScratch from "@std/internal/abi/types.ms",
	budget_of, engine_error, ms_re_has_match, new_scan,
	zero_budget from "@std/internal/regex/engine.ms",
	I64_MAX, NO_POS from "@std/internal/runtime/count.ms",
	limit_exceeded from "@std/internal/runtime/errors.ms",
)

// Matching, captures, spans, and split over a compiled `Regex`. Compilation lives in
// `regex/compile.ms` and replacement in `regex/replace.ms`.

export fn re_matches(re &Regex, text &String) Bool {
	return ms_re_has_match(re, text.view_bytes()) == 1
}

export fn re_find_span(re &Regex, text &String) RegexSpan? {
	raw := text.view_bytes()
	data := ms_regex_scratch(re)
	var sc = new_scan()
	if sc.step(re, data, raw) == 1 { return RegexSpan(sc.s, sc.e) }

	return null
}

export fn re_find_all(re &Regex, text &String, max_matches UInt?) List[String]! {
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
	re &Regex, text &String, max_matches UInt?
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

export fn re_split(re &Regex, text &String, max_pieces UInt?) List[String]! {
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

export fn re_captures(re &Regex, text &String) List[String] {
	raw := text.view_bytes()
	data := ms_regex_scratch(re)
	var sc = new_scan()
	if sc.step(re, data, raw) != 1 { return [] }

	pair_count := ms_regex_slots(re)
	var slots = zeros(pair_count * 2)
	ms_regex_copy_slots(data, slots)
	return group_texts(text, slots, 0, pair_count)
}

export fn re_captures_all(
	re &Regex, text &String, max_matches UInt?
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

		ms_regex_copy_slots(data, slots)
		out.append(group_texts(text, slots, 0, pair_count))
	}

	return ok(out)
}

export fn re_named_capture_pairs(re &Regex, text &String) List[String] {
	raw := text.view_bytes()
	data := ms_regex_scratch(re)
	var sc = new_scan()
	if sc.step(re, data, raw) != 1 { return [] }

	pair_count := ms_regex_slots(re)
	var slots = zeros(pair_count * 2)
	ms_regex_copy_slots(data, slots)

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
	re &Regex, text &String, max_captures UInt?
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
	ms_regex_copy_slots(data, slots)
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
	re &Regex, text &String, max_matches, max_captures UInt?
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
	re &Regex, data &RegexScratch, raw &Bytes, pair_count UInt, var budget &SpanBudget
) List[List[RegexSpan?]]! {
	var slots = zeros(pair_count * 2)
	var out List[List[RegexSpan?]] = []
	var sc = new_scan()

	while true {
		rc := sc.step(re, data, raw)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if not budget.charge(pair_count) { return error(limit_exceeded()) }

		ms_regex_copy_slots(data, slots)
		out.append(span_slots(slots, pair_count))
	}

	return ok(out)
}
