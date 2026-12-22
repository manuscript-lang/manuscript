// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	RegexSpan from "@std/regex.ms",
	is_digit, is_hex_digit from "@std/unicode.ms",

	ms_regex_compile, ms_regex_copy_slots, ms_regex_exec, ms_regex_group_name,
	ms_regex_scratch_put, ms_regex_scratch_take,
	ms_regex_slots from "@std/internal/abi/data.ms",
	MsRegexFailure, RegexOwner, RegexScratch from "@std/internal/abi/types.ms",
	I64_MAX, NO_POS, limit_exceeded from "@std/internal/runtime/errors.ms",
	byte_at, hex_value from "@std/internal/text/ascii.ms",
)

// Pattern dialect screening: rejects PCRE2 syntax the engine's dialect excludes
// (lookaround, recursion, back-references, verbs, callouts) before compiling, and maps
// engine error offsets to source columns.

type ScreenRes {
	next UInt
	why String = ""
	at UInt = 0
}

fn clean(next UInt) ScreenRes {
	return ScreenRes(next: next)
}

fn flaw(why String, at UInt) ScreenRes {
	return ScreenRes(why: why, at: at, next: at)
}

fn column_of(pat &Bytes, offset UInt) UInt {
	var col UInt = 1
	limit := offset.min(pat.length())

	for i in 0..limit {
		b := pat.get(i)

		if b == b'\n' {
			col = 1
		} else if (b & 0xC0) != 0x80 {
			col += 1
		}
	}

	return col
}

fn hex_escape_ok(pat &Bytes, i UInt) Bool {
	n := pat.length()

	if byte_at(pat, i + 2) == 123 {
		var j UInt = i + 3
		while j < n and hex_value(pat[j]) >= 0 { j += 1 }
		return j > i + 3 and byte_at(pat, j) == 125
	}

	return is_hex_digit(byte_at(pat, i + 2))
}

fn bad_hex_escape(pat &Bytes, i UInt) Bool {
	return byte_at(pat, i + 1) == 120 and not hex_escape_ok(pat, i)
}

fn skip_posix_class(pat &Bytes, start UInt) UInt {
	n := pat.length()
	q := pat.get(start + 1)
	var j UInt = start + 2

	while j + 1 < n {
		if pat.get(j) == q and pat.get(j + 1) == b']' { return j + 2 }

		j += 1
	}

	return start + 1
}

// Offset past a `[` inside a class: a POSIX class `[:...:]` is skipped whole.
fn skip_bracket(pat &Bytes, j UInt) UInt {
	nx := byte_at(pat, j + 1)
	if nx == 58 or nx == 46 or nx == 61 { return skip_posix_class(pat, j) }

	return j + 1
}

// How far past the `[` at `at` a leading `^` and a literal `]` extend the class.
fn class_lead(pat &Bytes, at UInt) UInt {
	var k UInt = at
	if byte_at(pat, k + 1) == 94 { k += 1 }
	if byte_at(pat, k + 1) == 93 { k += 1 }
	return k - at
}

fn screen_class(pat &Bytes, start UInt) ScreenRes {
	n := pat.length()
	var j UInt = start + 1 + class_lead(pat, start)

	while j < n and pat.get(j) != b']' {
		b := pat.get(j)

		if b == b'\\' {
			if bad_hex_escape(pat, j) { return flaw("invalid hexadecimal escape", j) }

			j += 2
		} else if b == b'[' {
			j = skip_bracket(pat, j)
		} else {
			j += 1
		}
	}

	return clean(j + 1)
}

fn refused_look(e, f Int) String {
	if e == 61 or e == 33 { return "lookahead is not supported" }
	if e == 60 and (f == 61 or f == 33) { return "lookbehind is not supported" }

	return ""
}

fn is_recursion(e, f Int) Bool {
	return (e == 82 or e == 38 or is_digit(e) or ((e == 43 or e == 45) and is_digit(f)))
}

fn refused_call(e, f Int) String {
	if is_recursion(e, f) { return "recursion and subroutine calls are not supported" }
	if e == 80 and (f == 62 or f == 61) {
		return "back-references and subroutine calls are not supported"
	}

	return ""
}

fn refused_group(e, f Int) String {
	look := refused_look(e, f)
	if look != "" { return look }

	call := refused_call(e, f)
	if call != "" { return call }
	if e == 40 { return "conditional groups are not supported" }
	if e == 67 { return "callouts are not supported" }

	return ""
}

fn is_flag_byte(c UInt8) Bool {
	return (
		c == b'i' or c == b'm' or c == b's' or c == b'x' or c == b'U' or c == b'u'
		or c == b'R'
	)
}

fn flag_flaw(pat &Bytes, open UInt) ScreenRes {
	n := pat.length()
	var seen = [false].repeated(256)
	var negated = false
	var j UInt = open + 2

	while j < n {
		c := pat.get(j)
		cu := c.to_uint64()
		if c == b')' or c == b':' { return clean(open + 1) }

		if c == b'-' {
			if negated { return flaw("flag negation operator repeated", j) }

			negated = true
		} else if is_flag_byte(c) {
			if seen[cu] { return flaw("duplicate flag", j) }

			seen[cu] = true
		} else {
			return clean(open + 1)
		}

		j += 1
	}

	return clean(open + 1)
}

// Screens the `(?` group at `start`: refused constructs, repeated flags, and `(?#...)`
// comments (skipped whole).
fn screen_extended(pat &Bytes, start UInt) ScreenRes {
	e := byte_at(pat, start + 2)
	why := refused_group(e, byte_at(pat, start + 3))
	if why != "" { return flaw(why, start) }

	bad := flag_flaw(pat, start)
	if bad.why != "" { return bad }
	if e != 35 { return clean(start + 1) }

	var k UInt = start + 3
	while k < pat.length() and pat.get(k) != b')' { k += 1 }
	return clean(if k < pat.length() { k + 1 } else { k })
}

fn screen_group(pat &Bytes, start UInt) ScreenRes {
	d := byte_at(pat, start + 1)
	if d == 42 { return flaw("verbs are not supported", start) }
	if d == 63 { return screen_extended(pat, start) }

	return clean(start + 1)
}

// Offset past the `\Q...\E` quotation whose body starts at `from`.
fn skip_quoted(pat &Bytes, from UInt) UInt {
	n := pat.length()
	var i UInt = from
	while i < n and not (byte_at(pat, i) == 92 and byte_at(pat, i + 1) == 69) { i += 1 }
	return i + 2
}

fn screen_escape(pat &Bytes, i UInt) ScreenRes {
	d := byte_at(pat, i + 1)
	if d == 81 { return clean(skip_quoted(pat, i + 2)) }
	if d == 103 or d == 107 {
		return flaw("back-references and subroutine calls are not supported", i)
	}
	if bad_hex_escape(pat, i) { return flaw("invalid hexadecimal escape", i) }

	return clean(i + 2)
}

type FlagScan {
	matched, scoped, x_set, x_val Bool
	next UInt
}

fn scan_group_flags(pat &Bytes, open UInt) FlagScan {
	if byte_at(pat, open + 1) != 63 {
		return FlagScan(false, false, false, false, open + 1)
	}

	n := pat.length()
	var j UInt = open + 2
	var negated = false
	var x_set = false
	var x_val = false

	if byte_at(pat, j) == 94 {
		x_set = true
		x_val = false
		j += 1
	}

	while j < n {
		c := pat.get(j)
		if c == b')' or c == b':' {
			return FlagScan(true, c == b':', x_set, x_val, j + 1)
		}

		if c == b'-' {
			negated = true
		} else if is_flag_byte(c) {
			if c == b'x' {
				x_set = true
				x_val = not negated
			}
		} else {
			return FlagScan(false, false, false, false, open + 1)
		}

		j += 1
	}

	return FlagScan(false, false, false, false, open + 1)
}

fn skip_x_comment(pat &Bytes, from UInt) UInt {
	n := pat.length()
	var i UInt = from
	while i < n and pat.get(i) != b'\n' { i += 1 }
	return i
}

fn screen_open(
	pat &Bytes, i UInt, var x_mode &Bool, var x_stack &List[Bool]
) ScreenRes {
	res := screen_group(pat, i)
	if res.why != "" { return res }
	if byte_at(pat, i + 1) == 63 and byte_at(pat, i + 2) == 35 { return res }

	fs := scan_group_flags(pat, i)

	if fs.matched and not fs.scoped {
		if fs.x_set { x_mode = fs.x_val }
		return clean(fs.next)
	}

	x_stack.append(x_mode)
	if fs.matched and fs.x_set { x_mode = fs.x_val }
	return clean(if fs.matched { fs.next } else { res.next })
}

fn screen_step(
	pat &Bytes, i UInt, var x_mode &Bool, var x_stack &List[Bool]
) ScreenRes {
	b := pat.get(i)
	if x_mode and b == b'#' { return clean(skip_x_comment(pat, i + 1)) }

	if b == b')' {
		if not x_stack.is_empty() { x_mode = x_stack.pop() or false }
		return clean(i + 1)
	}

	if b == b'\\' { return screen_escape(pat, i) }
	if b == b'[' { return screen_class(pat, i) }
	if b == b'(' { return screen_open(pat, i, x_mode, x_stack) }

	return clean(i + 1)
}

fn screen_pattern(pat &Bytes) ScreenRes {
	n := pat.length()
	var i UInt = 0
	var x_mode = false
	var x_stack List[Bool] = []

	while i < n {
		res := screen_step(pat, i, x_mode, x_stack)
		if res.why != "" { return res }

		i = res.next
	}

	return clean(i)
}

fn unclosed_group(pat &Bytes) UInt {
	n := pat.length()
	var stack List[UInt] = []
	var in_class = false
	var at UInt = 0

	while at < n {
		b := pat.get(at)

		if b == b'\\' {
			at += 2
			continue
		} else if in_class {
			in_class = b != b']'
		} else if b == b'[' {
			in_class = true
			at += class_lead(pat, at)
		} else if b == b'(' {
			stack.append(at)
		} else if b == b')' and not stack.is_empty() {
			void stack.pop()
		}

		at += 1
	}

	return stack.last() or 0
}

fn unclosed_class(pat &Bytes) UInt {
	n := pat.length()
	var open UInt = 0
	var in_class = false
	var at UInt = 0

	while at < n {
		b := pat.get(at)

		if b == b'\\' {
			at += 2
			continue
		} else if not in_class and b == b'[' {
			in_class = true
			open = at
		} else if (
			in_class and b == b']' and at > open + 1
			and not (at == open + 2 and pat.get(open + 1) == b'^')
		) {
			in_class = false
		}

		at += 1
	}

	return open
}

// Offset of the name in a `(?P<name>` or `(?<name>` group header at `at`, or 0.
fn group_name_start(pat &Bytes, at UInt) UInt {
	if byte_at(pat, at) != 40 or byte_at(pat, at + 1) != 63 { return 0 }

	c := byte_at(pat, at + 2)
	d := byte_at(pat, at + 3)
	if c == 80 and d == 60 { return at + 4 }
	if c == 60 and d != 61 and d != 33 { return at + 3 }

	return 0
}

fn duplicate_name(pat &Bytes) UInt {
	n := pat.length()
	var seen List[Bytes] = []
	var at UInt = 0

	while at + 3 < n {
		if pat.get(at) == b'\\' {
			at += 2
			continue
		}

		name := group_name_start(pat, at)

		if name == 0 {
			at += 1
			continue
		}

		var end UInt = name
		while end < n and pat.get(end) != b'>' { end += 1 }

		cur := pat.view(name, end)
		if seen.contains(cur) { return name }

		seen.append(cur.clone())
		at += 1
	}

	return 0
}

RE_PATTERN_MAX UInt := 1048576

fn data_error(why &String, col UInt) Error {
	return Error(f"invalid data: {why} at column {col}", kind: "EBADMSG")
}

// Maps a compile failure to the dialect's error, with the column of the cause.
fn compile_failure(pat &Bytes, built &MsRegexFailure) Error {
	return match built.code {
		-2 => data_error("back-references and subroutine calls are not supported", 1)
		114 => data_error("unclosed group", column_of(pat, unclosed_group(pat)))
		143 => data_error(
			"duplicate capture group name", column_of(pat, duplicate_name(pat))
		)
		106 => data_error(
			"unclosed character class", column_of(pat, unclosed_class(pat))
		)
		_ => data_error(built.message, column_of(pat, built.offset.to_uint64() or 0))
	}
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
	if made != null { return ok(made) }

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

fn ms_re_has_match(re Ptr[RegexOwner]?, raw &Bytes) Int {
	scratch := ms_regex_scratch(re)
	var s UInt = 0
	var e UInt = 0
	return ms_regex_exec(re, scratch.data, raw, 0, s, e)
}

fn char_end(raw &Bytes, pos UInt) UInt {
	len := raw.length()
	var step UInt = 1
	while pos + step < len and (raw.get(pos + step) & 0xC0) == 0x80 {
		step += 1
	}
	return pos + step
}

// The iteration state of one scan over a subject: where the next search starts, where
// the previous match ended, and the span of the match `step` last returned.
export type Scan {
	pos UInt = 0
	prev_end UInt = NO_POS
	s, e UInt = 0
}

// Advances to the next accepted match: 1 (span in `s`, `e`), 0 (none left), or a
// negative engine status. An empty match directly after the previous match is skipped.
fn var Scan.advance(re Ptr[RegexOwner]?, data &MatchScratch, raw &Bytes) Int {
	len := raw.length()

	while self.pos <= len {
		var s UInt = 0
		var e UInt = 0
		rc := ms_regex_exec(re, data.data, raw, self.pos, s, e)
		if rc != 1 { return rc }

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

// Whether another match was found (span in `s`, `e`); an engine failure is an error.
fn var Scan.step(re Ptr[RegexOwner]?, data &MatchScratch, raw &Bytes) Bool! {
	rc := self.advance(re, data, raw)
	if rc < 0 { return engine_error(rc) }

	return ok(rc == 1)
}

fn engine_error[T](rc Int) T! {
	if rc == -1 { return error(limit_exceeded()) }
	return error(Error("regex match failed", kind: "EIO"))
}

// A zero budget accepts only a subject with no match at all.
fn zero_budget(re Ptr[RegexOwner]?, raw &Bytes) Void! {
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
	var sc = Scan()
	if sc.advance(re, data, raw) == 1 { return RegexSpan(sc.s, sc.e) }

	return null
}

export fn re_find_all(
	re Ptr[RegexOwner]?, text &String, max_matches UInt?
) List[String]! {
	spans := re_find_all_spans(re, text, max_matches)?
	return ok(spans.map(span => text.slice(span.start, span.end)))
}

export fn re_find_all_spans(
	re Ptr[RegexOwner]?, text &String, max_matches UInt?
) List[RegexSpan]! {
	limit := max_matches or I64_MAX
	raw := text.view_bytes()

	if limit == 0 {
		zero_budget(re, raw)?
		return ok([])
	}

	data := ms_regex_scratch(re)
	var out List[RegexSpan] = []
	var sc = Scan()

	while true {
		if not sc.step(re, data, raw)? { break }
		if out.length() == limit { return error(limit_exceeded()) }

		out.append(RegexSpan(sc.s, sc.e))
	}

	return ok(out)
}

export fn re_split(re Ptr[RegexOwner]?, text &String, max_pieces UInt?) List[String]! {
	has_max := max_pieces != null
	raw_limit := max_pieces or I64_MAX
	if has_max and raw_limit == 0 { return error(limit_exceeded()) }

	match_limit := if has_max { raw_limit - 1 } else { I64_MAX }
	raw := text.view_bytes()
	data := ms_regex_scratch(re)
	var out List[String] = []
	var sc = Scan()
	var piece_start UInt = 0

	while true {
		if not sc.step(re, data, raw)? { break }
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

fn first_match_slots(re Ptr[RegexOwner]?, raw &Bytes) List[UInt]? {
	data := ms_regex_scratch(re)
	var sc = Scan()
	if sc.advance(re, data, raw) != 1 { return null }

	var slots = zeros(ms_regex_slots(re) * 2)
	ms_regex_copy_slots(data.data, slots)
	return slots
}

fn span_text(text &String, s &RegexSpan?) String {
	if s == null { return "" }
	return text.slice(s.start, s.end)
}

fn spans_to_strings(text &String, spans &List[RegexSpan?]) List[String] {
	return spans.map(s => span_text(text, s))
}

export fn re_captures(re Ptr[RegexOwner]?, text &String) List[String] {
	slots := first_match_slots(re, text.view_bytes())
	if slots == null { return [] }

	return spans_to_strings(text, span_slots(slots, slots.length() / 2))
}

export fn re_captures_all(
	re Ptr[RegexOwner]?, text &String, max_matches UInt?
) List[List[String]]! {
	all := re_capture_all_spans(re, text, max_matches, null)?
	return ok(all.map(spans => spans_to_strings(text, spans)))
}

export fn re_named_captures(re Ptr[RegexOwner]?, text &String) Map[String, String] {
	slots := first_match_slots(re, text.view_bytes())
	if slots == null { return Map[String, String]() }

	var out = Map[String, String]()

	for g in 1..(slots.length() / 2) {
		gs := slots[g * 2]
		ge := slots[g * 2 + 1]
		if gs == NO_POS { continue }

		name := ms_regex_group_name(re, g)
		if name.is_empty() { continue }

		out.add(name, text.slice(gs, ge))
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
	limit := max_captures or I64_MAX
	pair_count := ms_regex_slots(re)
	raw := text.view_bytes()

	if pair_count > limit {
		zero_budget(re, raw)?
		return ok(null)
	}

	data := ms_regex_scratch(re)
	var sc = Scan()
	if not sc.step(re, data, raw)? { return ok(null) }

	var slots = zeros(pair_count * 2)
	ms_regex_copy_slots(data.data, slots)
	return ok(span_slots(slots, pair_count))
}

// The match and capture budgets of `re_capture_all_spans` and what they have used.
type SpanBudget {
	max_matches, max_captures UInt
	matches, used UInt = 0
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
		max_matches: max_matches or I64_MAX, max_captures: max_captures or I64_MAX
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
	var sc = Scan()

	while true {
		if not sc.step(re, data, raw)? { break }
		if not budget.charge(pair_count) { return error(limit_exceeded()) }

		ms_regex_copy_slots(data.data, slots)
		out.append(span_slots(slots, pair_count))
	}

	return ok(out)
}
