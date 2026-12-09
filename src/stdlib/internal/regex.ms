// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	Regex from "@std/regex.ms",

	I64_MAX,
	borrow_guard,
	budget_of,
	engine_error,
	invalid_input,
	is_negative,
	limit_exceeded,
	ms_re_copy_slots,
	ms_re_has_match,
	ms_re_slots,
	msstd_re_group_name,
	new_scan,
	zero_budget from "@std/internal/regex_engine.ms",
)

// Matching, captures, spans, and split over a compiled `Regex`. Compilation lives in
// `regex_compile.ms` and replacement in `regex_replace.ms`.

export fn re_matches(re Regex, text String) Bool {
	return ms_re_has_match(re, text.view_bytes()).to_int() == 1
}

export fn re_find_span(re Regex, text String) List[Int]? {
	raw := text.view_bytes()
	guard := borrow_guard(re)
	data := guard.data
	if data == null { return null }

	var sc = new_scan()
	if sc.step(re, data, raw) == 1 { return [sc.s, sc.e] }

	return null
}

export fn re_find_all(re Regex, text String, max_matches Int?) List[String]! {
	if is_negative(max_matches) { return invalid_input() }

	limit := budget_of(max_matches)
	raw := text.view_bytes()

	if limit == 0 {
		zero_budget(re, raw)?
		return ok([])
	}

	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	var out List[String] = []
	var sc = new_scan()

	while true {
		rc := sc.step(re, data, raw)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if out.length() == limit { return limit_exceeded() }

		out.append(text.slice(sc.s, sc.e))
	}

	return ok(out)
}

export fn re_find_all_spans(re Regex, text String, max_matches Int?) List[Int]! {
	if is_negative(max_matches) { return invalid_input() }

	limit := budget_of(max_matches)
	raw := text.view_bytes()

	if limit == 0 {
		zero_budget(re, raw)?
		return ok([])
	}

	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	var out List[Int] = []
	var sc = new_scan()
	var matches = 0

	while true {
		rc := sc.step(re, data, raw)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if matches == limit { return limit_exceeded() }

		matches += 1
		out.append(sc.s)
		out.append(sc.e)
	}

	return ok(out)
}

export fn re_split(re Regex, text String, max_pieces Int?) List[String]! {
	if is_negative(max_pieces) { return invalid_input() }

	has_max := max_pieces != null
	raw_limit := budget_of(max_pieces)
	if has_max and raw_limit == 0 { return limit_exceeded() }

	match_limit := if has_max { raw_limit - 1 } else { I64_MAX }
	raw := text.view_bytes()
	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	var out List[String] = []
	var sc = new_scan()
	var piece_start = 0

	while true {
		rc := sc.step(re, data, raw)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if out.length() == match_limit { return limit_exceeded() }

		out.append(text.slice(piece_start, sc.s))
		piece_start = sc.e
	}

	out.append(text.slice(piece_start, raw.length()))
	return ok(out)
}

// The text of groups `first..pair_count` in `slots`; a group that did not take part
// is "".
fn group_texts(text String, slots List[Int], first, pair_count Int) List[String] {
	var out = List[String](reserve: pair_count - first)

	for g in first..pair_count {
		gs := slots[g * 2]
		ge := slots[g * 2 + 1]
		out.append(if gs < 0 { "" } else { text.slice(gs, ge) })
	}

	return out
}

export fn re_captures(re Regex, text String) List[String] {
	raw := text.view_bytes()
	guard := borrow_guard(re)
	data := guard.data
	if data == null { return [] }

	var sc = new_scan()
	if sc.step(re, data, raw) != 1 { return [] }

	pair_count := ms_re_slots(re)
	var slots = [0].repeated(pair_count * 2)
	ms_re_copy_slots(re, data, slots)
	return group_texts(text, slots, 0, pair_count)
}

export fn re_captures_all(re Regex, text String, max_matches Int?) List[List[String]]! {
	if is_negative(max_matches) { return invalid_input() }

	limit := budget_of(max_matches)
	raw := text.view_bytes()

	if limit == 0 {
		zero_budget(re, raw)?
		return ok([])
	}

	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	pair_count := ms_re_slots(re)
	var slots = [0].repeated(pair_count * 2)
	var out List[List[String]] = []
	var sc = new_scan()

	while true {
		rc := sc.step(re, data, raw)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if out.length() == limit { return limit_exceeded() }

		ms_re_copy_slots(re, data, slots)
		out.append(group_texts(text, slots, 0, pair_count))
	}

	return ok(out)
}

export fn re_named_capture_pairs(re Regex, text String) List[String] {
	raw := text.view_bytes()
	guard := borrow_guard(re)
	data := guard.data
	if data == null { return [] }

	var sc = new_scan()
	if sc.step(re, data, raw) != 1 { return [] }

	pair_count := ms_re_slots(re)
	var slots = [0].repeated(pair_count * 2)
	ms_re_copy_slots(re, data, slots)

	var out List[String] = []

	for g in 1..pair_count {
		gs := slots[g * 2]
		ge := slots[g * 2 + 1]
		if gs < 0 { continue }

		name := msstd_re_group_name(re, g)
		if name.is_empty() { continue }

		out.append(name)
		out.append(text.slice(gs, ge))
	}

	return out
}

export fn re_capture_spans(re Regex, text String, max_captures Int?) List[Int]! {
	if is_negative(max_captures) { return invalid_input() }

	limit := budget_of(max_captures)
	pair_count := ms_re_slots(re)
	raw := text.view_bytes()

	if pair_count > limit {
		zero_budget(re, raw)?
		return ok([])
	}

	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	var sc = new_scan()
	rc := sc.step(re, data, raw)
	if rc == 0 { return ok([]) }
	if rc < 0 { return engine_error(rc) }

	var slots = [0].repeated(pair_count * 2)
	ms_re_copy_slots(re, data, slots)

	var out = List[Int](reserve: 1 + pair_count * 2)
	out.append(pair_count)
	out.extend(slots)
	return ok(out)
}

// The match and capture budgets of `re_capture_all_spans` and what they have used.
type SpanBudget {
	max_matches, max_captures, matches, used Int
}

// Charges one match of `pair_count` slots; false when either budget would be exceeded.
fn var SpanBudget.charge(pair_count Int) Bool {
	if self.matches == self.max_matches { return false }
	if pair_count > self.max_captures - self.used { return false }

	self.matches += 1
	self.used += pair_count
	return true
}

export fn re_capture_all_spans(
	re Regex, text String, max_matches, max_captures Int?
) List[Int]! {
	if is_negative(max_matches) or is_negative(max_captures) { return invalid_input() }

	pair_count := ms_re_slots(re)
	raw := text.view_bytes()
	var budget = SpanBudget(
		max_matches: budget_of(max_matches), max_captures: budget_of(max_captures),
		matches: 0, used: 0
	)

	if budget.max_matches == 0 or pair_count > budget.max_captures {
		zero_budget(re, raw)?
		return ok([])
	}

	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	return collect_spans(re, data, raw, pair_count, budget)
}

// The slots of every match, led by the slot-pair count, within `budget`.
fn collect_spans(
	re Regex, data Ptr[Void], raw Bytes, pair_count Int, var budget SpanBudget
) List[Int]! {
	var slots = [0].repeated(pair_count * 2)
	var out List[Int] = []
	var sc = new_scan()

	while true {
		rc := sc.step(re, data, raw)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if not budget.charge(pair_count) { return limit_exceeded() }

		ms_re_copy_slots(re, data, slots)
		if out.is_empty() { out.append(pair_count) }
		out.extend(slots)
	}

	return ok(out)
}
