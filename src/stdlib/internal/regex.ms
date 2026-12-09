// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, list_ptr, pointer_to from "@std/c.ms",
	Regex from "@std/regex.ms",

	msrt_bytes_builder_with_capacity from "@std/internal/encoding.ms",
)

RE_PATTERN_MAX := 1048576
I64_MAX := 9223372036854775807
STRING_MAX_LENGTH := 2147483647
PCRE2_NEWLINE_LF := 2
PCRE2_COMPILE_OPTS := 0x001A0010 // PCRE2_UTF | PCRE2_UCP | PCRE2_DOLLAR_ENDONLY | PCRE2_NEVER_BACKSLASH_C
PCRE2_NO_UTF_CHECK := 0x40000000
PCRE2_INFO_BACKREFMAX := 2
PCRE2_INFO_CAPTURECOUNT := 4
PCRE2_INFO_NAMECOUNT := 17
PCRE2_INFO_NAMEENTRYSIZE := 18
PCRE2_INFO_NAMETABLE := 19
PCRE2_MATCH_LIMIT := 10000000
PCRE2_DEPTH_LIMIT := 250000
PCRE2_HEAP_LIMIT := 32768

extern type ReState {
	gen, code, ctx Ptr[Void]?
	slots Int64
}

extern type OvPair {
	start, end Int64
}

extern fn msrt_refbox_raw(box Regex) Ptr[Void]

extern fn msrt_refbox_ptr(box Regex) ConstPtr[ReState]

extern fn msrt_refbox_take_cache(box Ptr[Void]) Ptr[Void]?

extern fn msrt_refbox_put_cache(box, value Ptr[Void]) UInt8

extern fn msstd_re_gen() Ptr[Void]?

extern fn msstd_re_wrap(gen, code, ctx Ptr[Void], slots Int64) Regex

extern fn pcre2_general_context_free_8(g Ptr[Void]) Void

extern fn pcre2_compile_context_create_8(g Ptr[Void]) Ptr[Void]?

extern fn pcre2_compile_context_free_8(cc Ptr[Void]) Void

extern fn pcre2_set_newline_8(cc Ptr[Void], value UInt32) CInt

extern fn pcre2_compile_8(
	pat ConstPtr[UInt8],
	len CSize,
	opts UInt32,
	err Ptr[CInt],
	off Ptr[CSize],
	cc Ptr[Void],
) Ptr[Void]?

extern fn pcre2_code_free_8(code Ptr[Void]) Void

extern fn pcre2_pattern_info_8(code ConstPtr[Void], what UInt32, where Ptr[Void]) CInt

extern fn pcre2_match_context_create_8(g Ptr[Void]) Ptr[Void]?

extern fn pcre2_match_context_free_8(mc Ptr[Void]) Void

extern fn pcre2_set_match_limit_8(mc Ptr[Void], limit UInt32) CInt

extern fn pcre2_set_depth_limit_8(mc Ptr[Void], limit UInt32) CInt

extern fn pcre2_set_heap_limit_8(mc Ptr[Void], limit UInt32) CInt

extern fn pcre2_get_error_message_8(code CInt, buf Ptr[UInt8], len CSize) CInt

extern fn pcre2_match_data_create_8(ovec UInt32, g Ptr[Void]) Ptr[Void]?

extern fn pcre2_match_data_free_8(md Ptr[Void]) Void

extern fn pcre2_match_8(
	code ConstPtr[Void],
	subj ConstPtr[UInt8],
	len,
	start CSize,
	opts UInt32,
	md,
	mc Ptr[Void],
) CInt

extern fn pcre2_get_ovector_pointer_8(md Ptr[Void]) ConstPtr[Void]

fn c_u32(v Int) UInt32 {
	return v.to_uint32() or 0
}

fn c_size_of(v Int) CSize {
	return v.to_uint64() or 0
}

fn re_state(re Regex) ReState {
	return msrt_refbox_ptr(re).read()
}

fn ms_re_slots(re Regex) Int {
	return re_state(re).slots.to_int()
}

fn msstd_re_group_name(re Regex, group Int) String {
	code := re_state(re).code
	if code == null { return "" }

	var count UInt32 = 0
	var size UInt32 = 0
	var tbl_raw Ptr[Void]? = null
	cptr := code.as_const()
	void pcre2_pattern_info_8(cptr, c_u32(PCRE2_INFO_NAMECOUNT), pointer_to(count))
	void pcre2_pattern_info_8(cptr, c_u32(PCRE2_INFO_NAMEENTRYSIZE), pointer_to(size))
	void pcre2_pattern_info_8(cptr, c_u32(PCRE2_INFO_NAMETABLE), pointer_to(tbl_raw))
	n := count.to_int()
	stride := size.to_int()
	tbl_nn := tbl_raw
	if n == 0 or stride <= 2 or tbl_nn == null { return "" }

	tbl ConstPtr[UInt8] := tbl_nn.as_const()
	bytes := tbl.copy(n * stride)
	for k in 0..n {
		at := k * stride
		id := (bytes[at].to_int() << 8) | bytes[at + 1].to_int()
		if id != group { continue }

		var out = BytesBuilder()
		var p = at + 2
		while p < at + stride and bytes[p] != 0 {
			out.append(bytes[p])
			p += 1
		}
		return out.drain_string() or ""
	}
	return ""
}

type ScratchGuard {
	re, data Ptr[Void]?
}

fn move ScratchGuard.close() Void! {
	d := self.data
	r := self.re
	self.data = null
	self.re = null
	if d != null and r != null and msrt_refbox_put_cache(r, d) == 0 {
		pcre2_match_data_free_8(d)
	}
}

fn borrow_guard(re Regex) ScratchGuard {
	raw := msrt_refbox_raw(re)
	cached := msrt_refbox_take_cache(raw)
	if cached != null { return ScratchGuard(re: raw, data: cached) }

	st := re_state(re)
	gen := st.gen
	if gen == null { return ScratchGuard(re: raw, data: null) }

	md := pcre2_match_data_create_8(c_u32(st.slots.to_int()), gen)
	return ScratchGuard(re: raw, data: md)
}

fn run_pcre2_match(re Regex, md Ptr[Void], raw Bytes, start Int) CInt {
	st := re_state(re)
	code := st.code
	ctx := st.ctx
	if code == null or ctx == null { return -2 }

	rc := pcre2_match_8(
		code.as_const(),
		bytes_ptr(raw),
		c_size_of(raw.length()),
		c_size_of(start),
		c_u32(PCRE2_NO_UTF_CHECK),
		md,
		ctx,
	)
	if rc >= 0 { return 1 }
	if rc == -1 { return 0 }
	if rc == -47 or rc == -53 or rc == -63 or rc == -48 { return -1 }

	return -2
}

fn ms_re_has_match(re Regex, raw Bytes) CInt {
	guard := borrow_guard(re)
	md := guard.data
	if md == null { return -1 }

	return run_pcre2_match(re, md, raw, 0)
}

fn ms_re_step(
	re Regex,
	data Ptr[Void],
	raw Bytes,
	var pos, prev_end, s_out, e_out Int,
) CInt {
	len := raw.length()
	while pos <= len {
		rc := run_pcre2_match(re, data, raw, pos)
		if rc != 1 { return rc }

		ov_ptr ConstPtr[OvPair] := pcre2_get_ovector_pointer_8(data)
		pair := ov_ptr.read()
		s := pair.start.to_int()
		e := pair.end.to_int()
		accept := e != pos or s != prev_end

		if e == pos {
			var step = 1
			while pos + step < len and (raw.get(pos + step).to_int() & 0xC0) == 0x80 {
				step += 1
			}
			pos += step
		} else {
			pos = e
		}

		prev_end = e
		if accept {
			s_out = s
			e_out = e
			return 1
		}
	}
	return 0
}

fn ms_re_copy_slots(re Regex, data Ptr[Void], var slots List[Int]) Void {
	pair_count := ms_re_slots(re)
	p ConstPtr[Int64] := pcre2_get_ovector_pointer_8(data)
	ov := p.copy(pair_count * 2)
	for i in 0..pair_count {
		k := i * 2
		s := ov[k].to_int()
		e := ov[k + 1].to_int()
		slots[k] = if s < 0 { -1 } else { s }
		slots[k + 1] = if e < 0 { -1 } else { e }
	}
}

fn limit_exceeded[T]() T! {
	return error(Error("limit exceeded", kind: "EOVERFLOW"))
}

fn invalid_input[T]() T! {
	return error(Error("invalid input", kind: "EINVAL"))
}

fn engine_error[T](rc CInt) T! {
	if rc == -1 { return limit_exceeded() }
	return error(Error("regex match failed", kind: "EIO"))
}

fn is_negative(max Int?) Bool {
	v := max
	return v != null and v < 0
}

fn budget_of(max Int?) Int {
	v := max
	if v != null { return v }

	return I64_MAX
}

// ---- pattern dialect screening and error columns ----

fn column_of(pat Bytes, offset Int) Int {
	var col = 1
	limit := if offset < pat.length() { offset } else { pat.length() }

	for i in 0..limit {
		b := pat.get(i).to_int()

		if b == 10 {
			col = 1
		} else if (b & 0xC0) != 0x80 {
			col += 1
		}
	}

	return col
}

fn is_hex(c Int) Bool {
	return (c >= 48 and c <= 57) or (c >= 97 and c <= 102) or (c >= 65 and c <= 70)
}

fn hex_escape_ok(pat Bytes, i Int) Bool {
	n := pat.length()

	if i + 2 < n and pat.get(i + 2) == 123 {
		var j = i + 3
		while j < n and is_hex(pat.get(j).to_int()) { j += 1 }
		return j > i + 3 and j < n and pat.get(j) == 125
	}

	return i + 2 < n and is_hex(pat.get(i + 2).to_int())
}

fn skip_posix_class(pat Bytes, start Int) Int {
	n := pat.length()
	q := pat.get(start + 1)
	var j = start + 2
	while j + 1 < n and not (pat.get(j) == q and pat.get(j + 1) == 93) { j += 1 }
	return j + 2
}

type ScreenRes {
	why String
	at, next Int
}

fn screen_class(pat Bytes, start Int) ScreenRes {
	n := pat.length()
	var j = start + 1
	if j < n and pat.get(
		j
	) == 94 { j += 1 }
	if j < n and pat.get(j) == 93 { j += 1 }

	while j < n and pat.get(j) != 93 {
		b := pat.get(j).to_int()

		if b == 92 {
			if j + 1 < n and pat.get(j + 1) == 120 and not hex_escape_ok(pat, j) {
				return ScreenRes(why: "invalid hexadecimal escape", at: j, next: j)
			}

			j += 2
		} else if b == 91 and j + 1 < n {
			nx := pat.get(j + 1)

			if nx == 58 or nx == 46 or nx == 61 {
				j = skip_posix_class(pat, j)
			} else {
				j += 1
			}
		} else {
			j += 1
		}
	}

	return ScreenRes(why: "", at: 0, next: j + 1)
}

fn refused_group(e, f Int) String {
	if e == 61 or e == 33 { return "lookahead is not supported" }
	if e == 60 and (f == 61 or f == 33) { return "lookbehind is not supported" }
	if (
		e == 82
		or e == 38
		or (e >= 48 and e <= 57)
		or ((e == 43 or e == 45) and f >= 48 and f <= 57)
	) {
		return "recursion and subroutine calls are not supported"
	}
	if e == 80 and (f == 62 or f == 61) {
		return "back-references and subroutine calls are not supported"
	}
	if e == 40 { return "conditional groups are not supported" }
	if e == 67 { return "callouts are not supported" }

	return ""
}

fn is_flag_byte(c Int) Bool {
	return (
		c == 105
		or c == 109
		or c == 115
		or c == 120
		or c == 85
		or c == 117
		or c == 82
	)
}

fn flag_flaw(pat Bytes, open Int) ScreenRes {
	n := pat.length()
	var seen = [false].repeated(256)
	var negated = false
	var j = open + 2

	while j < n {
		c := pat.get(j).to_int()
		if c == 41 or c == 58 { return ScreenRes(why: "", at: 0, next: open + 1) }

		if c == 45 {
			if negated {
				return ScreenRes(why: "flag negation operator repeated", at: j, next: j)
			}

			negated = true
		} else if is_flag_byte(c) {
			if seen[c] {
				return ScreenRes(why: "duplicate flag", at: j, next: j)
			}

			seen[c] = true
		} else {
			return ScreenRes(why: "", at: 0, next: open + 1)
		}

		j += 1
	}

	return ScreenRes(why: "", at: 0, next: open + 1)
}

fn screen_group(pat Bytes, start Int) ScreenRes {
	n := pat.length()
	d := if start + 1 < n {
		pat.get(start + 1).to_int()
	} else {
		0
	}
	if d == 42 {
		return ScreenRes(why: "verbs are not supported", at: start, next: start)
	}

	if d == 63 {
		e := if start + 2 < n {
			pat.get(start + 2).to_int()
		} else {
			0
		}
		f := if start + 3 < n {
			pat.get(start + 3).to_int()
		} else {
			0
		}
		why := refused_group(e, f)
		if why != "" { return ScreenRes(why: why, at: start, next: start) }

		flaw := flag_flaw(pat, start)
		if flaw.why != "" { return flaw }

		if e == 35 {
			var k = start + 3
			while k < n and pat.get(k) != 41 { k += 1 }
			return ScreenRes(why: "", at: 0, next: k)
		}
	}

	return ScreenRes(why: "", at: 0, next: start + 1)
}

fn screen_pattern(pat Bytes) ScreenRes {
	n := pat.length()
	var i = 0

	while i < n {
		b := pat.get(i).to_int()

		if b == 92 {
			d := if i + 1 < n { pat.get(i + 1).to_int() } else { 0 }

			if d == 81 {
				i += 2
				while (
					i < n
					and not (
						pat.get(i) == 92
						and i + 1 < n
						and pat.get(i + 1) == 69
					)
				) {
					i += 1
				}
				i += 2
				continue
			}

			if d == 103 or d == 107 {
				return ScreenRes(
					why: "back-references and subroutine calls are not supported",
					at: i,
					next: i,
				)
			}
			if d == 120 and not hex_escape_ok(pat, i) {
				return ScreenRes(why: "invalid hexadecimal escape", at: i, next: i)
			}

			i += 2
		} else if b == 91 {
			res := screen_class(pat, i)
			if res.why != "" { return res }

			i = res.next
		} else if b == 40 {
			res := screen_group(pat, i)
			if res.why != "" { return res }

			i = res.next
		} else {
			i += 1
		}
	}

	return ScreenRes(why: "", at: 0, next: i)
}

fn unclosed_group(pat Bytes) Int {
	n := pat.length()
	var stack List[Int] = []
	var in_class = false
	var at = 0

	while at < n {
		b := pat.get(at).to_int()

		if b == 92 {
			at += 2
			continue
		} else if in_class {
			in_class = b != 93
		} else if b == 91 {
			in_class = true
			if at + 1 < n and pat.get(
				at + 1
			) == 94 { at += 1 }
			if at + 1 < n and pat.get(at + 1) == 93 { at += 1 }
		} else if b == 40 {
			stack.append(at)
		} else if b == 41 and not stack.is_empty() {
			void stack.pop()
		}

		at += 1
	}

	if stack.is_empty() { return 0 }

	return stack[stack.length() - 1]
}

fn unclosed_class(pat Bytes) Int {
	n := pat.length()
	var open = 0
	var in_class = false
	var at = 0

	while at < n {
		b := pat.get(at).to_int()

		if b == 92 {
			at += 2
			continue
		} else if not in_class and b == 91 {
			in_class = true
			open = at
		} else if (
			in_class
			and b == 93
			and at > open + 1
			and not (at == open + 2 and pat.get(open + 1) == 94)
		) {
			in_class = false
		}

		at += 1
	}

	return open
}

fn duplicate_name(pat Bytes) Int {
	n := pat.length()
	var seen List[Bytes] = []
	var at = 0

	while at + 3 < n {
		if pat.get(at) == 92 {
			at += 2
			continue
		}

		var name = 0

		if (
			pat.get(at) == 40
			and pat.get(at + 1) == 63
			and pat.get(at + 2) == 80
			and pat.get(at + 3) == 60
		) {
			name = at + 4
		} else if (
			pat.get(at) == 40
			and pat.get(at + 1) == 63
			and pat.get(at + 2) == 60
			and pat.get(at + 3) != 61
			and pat.get(at + 3) != 33
		) {
			name = at + 3
		}

		if name == 0 {
			at += 1
			continue
		}

		var end = name
		while end < n and pat.get(end) != 62 { end += 1 }

		cur := pat.view(name, end)
		for prev in seen {
			if prev == cur { return name }
		}
		seen.append(cur.clone())
		at += 1
	}

	return 0
}

fn compile_pcre2(pat Bytes) Regex! {
	gen := msstd_re_gen()
	if gen == null {
		return error(Error("invalid data: out of memory at column 1", kind: "EBADMSG"))
	}

	opt := pcre2_compile_context_create_8(gen)
	if opt == null {
		pcre2_general_context_free_8(gen)
		return error(Error("invalid data: out of memory at column 1", kind: "EBADMSG"))
	}

	void pcre2_set_newline_8(opt, c_u32(PCRE2_NEWLINE_LF))
	var ce CInt = 0
	var off CSize = 0
	code := pcre2_compile_8(
		bytes_ptr(pat),
		c_size_of(pat.length()),
		c_u32(PCRE2_COMPILE_OPTS),
		pointer_to(ce),
		pointer_to(off),
		opt,
	)
	pcre2_compile_context_free_8(opt)

	if code == null {
		pcre2_general_context_free_8(gen)
		code_i := ce.to_int()
		if code_i == 114 {
			col := column_of(pat, unclosed_group(pat))
			return error(
				Error(
					f"invalid data: unclosed group at column {col}",
					kind: "EBADMSG",
				)
			)
		}
		if code_i == 143 {
			col := column_of(pat, duplicate_name(pat))
			return error(
				Error(
					f"invalid data: duplicate capture group name at column {col}",
					kind: "EBADMSG",
				)
			)
		}
		if code_i == 106 {
			col := column_of(pat, unclosed_class(pat))
			return error(
				Error(
					f"invalid data: unclosed character class at column {col}",
					kind: "EBADMSG",
				)
			)
		}

		b0 UInt8 := 0
		var mbuf = [b0].repeated(160)
		mlen := pcre2_get_error_message_8(ce, list_ptr(mbuf), c_size_of(160)).to_int()
		var msg = "invalid pattern"

		if mlen >= 0 {
			var bb = BytesBuilder()
			for k in 0..mlen { bb.append(mbuf[k]) }
			msg = bb.drain_string() or "invalid pattern"
		}

		col := column_of(pat, off.to_int() or 0)
		return error(Error(f"invalid data: {msg} at column {col}", kind: "EBADMSG"))
	}

	var backref UInt32 = 0
	var captures UInt32 = 0
	void pcre2_pattern_info_8(
		code.as_const(),
		c_u32(PCRE2_INFO_BACKREFMAX),
		pointer_to(backref),
	)
	void pcre2_pattern_info_8(
		code.as_const(),
		c_u32(PCRE2_INFO_CAPTURECOUNT),
		pointer_to(captures),
	)
	ctx := if backref.to_int() == 0 { pcre2_match_context_create_8(gen) } else { null }

	if ctx == null {
		pcre2_code_free_8(code)
		pcre2_general_context_free_8(gen)
		if backref.to_int() != 0 {
			return error(
				Error(
					"invalid data: back-references and subroutine calls are not supported at column 1",
					kind: "EBADMSG",
				)
			)
		}
		return error(Error("invalid data: out of memory at column 1", kind: "EBADMSG"))
	}

	void pcre2_set_match_limit_8(ctx, c_u32(PCRE2_MATCH_LIMIT))
	void pcre2_set_depth_limit_8(ctx, c_u32(PCRE2_DEPTH_LIMIT))
	void pcre2_set_heap_limit_8(ctx, c_u32(PCRE2_HEAP_LIMIT))
	return ok(msstd_re_wrap(gen, code, ctx, captures.to_int() + 1))
}

export fn re_compile(pattern String) Regex! {
	pat := pattern.view_bytes()
	if pat.length() > RE_PATTERN_MAX {
		return error(
			Error(
				"invalid data: pattern is too long at column 1",
				kind: "EBADMSG",
			)
		)
	}

	screen := screen_pattern(pat)

	if screen.why != "" {
		col := column_of(pat, screen.at)
		return error(
			Error(
				f"invalid data: {screen.why} at column {col}",
				kind: "EBADMSG",
			)
		)
	}

	return compile_pcre2(pat)
}

// ---- matching, captures, spans, split, replace ----

export fn re_matches(re Regex, text String) Bool {
	return ms_re_has_match(re, text.view_bytes()).to_int() == 1
}

export fn re_find_span(re Regex, text String) List[Int]? {
	raw := text.view_bytes()
	guard := borrow_guard(re)
	data := guard.data
	if data == null { return null }

	var pos = 0
	var prev_end = -1
	var s = 0
	var e = 0
	rc := ms_re_step(re, data, raw, pos, prev_end, s, e)
	if rc == 1 { return [s, e] }

	return null
}

export fn re_find_all(re Regex, text String, max_matches Int?) List[String]! {
	if is_negative(max_matches) { return invalid_input() }

	limit := budget_of(max_matches)
	raw := text.view_bytes()
	len := raw.length()

	if limit == 0 {
		if ms_re_has_match(re, raw) != 0 { return limit_exceeded() }
		return ok([])
	}

	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	var out List[String] = []
	var pos = 0
	var prev_end = -1
	var s = 0
	var e = 0

	while true {
		rc := ms_re_step(re, data, raw, pos, prev_end, s, e)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if out.length() == limit { return limit_exceeded() }

		out.append(text.slice(s, e))
	}

	return ok(out)
}

export fn re_find_all_spans(re Regex, text String, max_matches Int?) List[Int]! {
	if is_negative(max_matches) { return invalid_input() }

	limit := budget_of(max_matches)
	raw := text.view_bytes()
	len := raw.length()

	if limit == 0 {
		if ms_re_has_match(re, raw) != 0 { return limit_exceeded() }
		return ok([])
	}

	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	var out List[Int] = []
	var pos = 0
	var prev_end = -1
	var s = 0
	var e = 0
	var matches = 0

	while true {
		rc := ms_re_step(re, data, raw, pos, prev_end, s, e)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if matches == limit { return limit_exceeded() }

		matches += 1
		out.append(s)
		out.append(e)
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
	len := raw.length()
	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	var out List[String] = []
	var pos = 0
	var prev_end = -1
	var s = 0
	var e = 0
	var piece_start = 0

	while true {
		rc := ms_re_step(re, data, raw, pos, prev_end, s, e)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if out.length() == match_limit { return limit_exceeded() }

		out.append(text.slice(piece_start, s))
		piece_start = e
	}

	out.append(text.slice(piece_start, len))
	return ok(out)
}

export fn re_captures(re Regex, text String) List[String] {
	raw := text.view_bytes()
	guard := borrow_guard(re)
	data := guard.data
	if data == null { return [] }

	var pos = 0
	var prev_end = -1
	var s = 0
	var e = 0
	rc := ms_re_step(re, data, raw, pos, prev_end, s, e)
	if rc != 1 { return [] }

	pair_count := ms_re_slots(re)
	var slots = [0].repeated(pair_count * 2)
	ms_re_copy_slots(re, data, slots)

	var out = List[String](reserve: pair_count)

	for g in 0..pair_count {
		gs := slots[g * 2]
		ge := slots[g * 2 + 1]
		out.append(if gs < 0 { "" } else { text.slice(gs, ge) })
	}

	return out
}

export fn re_captures_all(re Regex, text String, max_matches Int?) List[List[String]]! {
	if is_negative(max_matches) { return invalid_input() }

	limit := budget_of(max_matches)
	raw := text.view_bytes()
	len := raw.length()

	if limit == 0 {
		if ms_re_has_match(re, raw) != 0 { return limit_exceeded() }
		return ok([])
	}

	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	pair_count := ms_re_slots(re)
	var slots = [0].repeated(pair_count * 2)
	var out List[List[String]] = []
	var pos = 0
	var prev_end = -1
	var s = 0
	var e = 0

	while true {
		rc := ms_re_step(re, data, raw, pos, prev_end, s, e)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if out.length() == limit { return limit_exceeded() }

		ms_re_copy_slots(re, data, slots)

		var row = List[String](reserve: pair_count)

		for g in 0..pair_count {
			gs := slots[g * 2]
			ge := slots[g * 2 + 1]
			row.append(if gs < 0 { "" } else { text.slice(gs, ge) })
		}

		out.append(row)
	}

	return ok(out)
}

export fn re_named_capture_pairs(re Regex, text String) List[String] {
	raw := text.view_bytes()
	guard := borrow_guard(re)
	data := guard.data
	if data == null { return [] }

	var pos = 0
	var prev_end = -1
	var s = 0
	var e = 0
	rc := ms_re_step(re, data, raw, pos, prev_end, s, e)
	if rc != 1 { return [] }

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
	len := raw.length()

	if pair_count > limit {
		if ms_re_has_match(re, raw) != 0 { return limit_exceeded() }
		return ok([])
	}

	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	var pos = 0
	var prev_end = -1
	var s = 0
	var e = 0
	rc := ms_re_step(re, data, raw, pos, prev_end, s, e)
	if rc == 0 { return ok([]) }
	if rc < 0 { return engine_error(rc) }

	var slots = [0].repeated(pair_count * 2)
	ms_re_copy_slots(re, data, slots)

	var out = List[Int](reserve: 1 + pair_count * 2)
	out.append(pair_count)
	out.extend(slots)
	return ok(out)
}

export fn re_capture_all_spans(
	re Regex,
	text String,
	max_matches,
	max_captures Int?,
) List[Int]! {
	if is_negative(max_matches) or is_negative(max_captures) { return invalid_input() }

	m_limit := budget_of(max_matches)
	c_limit := budget_of(max_captures)
	pair_count := ms_re_slots(re)
	raw := text.view_bytes()
	len := raw.length()

	if m_limit == 0 or pair_count > c_limit {
		if ms_re_has_match(re, raw) != 0 { return limit_exceeded() }
		return ok([])
	}

	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	var slots = [0].repeated(pair_count * 2)
	var out List[Int] = []
	var matches = 0
	var used = 0
	var pos = 0
	var prev_end = -1
	var s = 0
	var e = 0

	while true {
		rc := ms_re_step(re, data, raw, pos, prev_end, s, e)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }
		if matches == m_limit or pair_count > c_limit - used { return limit_exceeded() }

		ms_re_copy_slots(re, data, slots)
		if out.is_empty() {
			out.append(pair_count)
		}
		out.extend(slots)
		matches += 1
		used += pair_count
	}

	return ok(out)
}

fn append_bounded(var out BytesBuilder, chunk Bytes, limit Int) Bool {
	add := chunk.length()
	cur := out.length()
	if add > limit - cur or add > STRING_MAX_LENGTH - cur { return false }

	out.append_bytes(chunk)
	return true
}

fn append_dollar(var out BytesBuilder, limit Int) Bool {
	cur := out.length()
	if 1 > limit - cur or 1 > STRING_MAX_LENGTH - cur { return false }

	out.append(36)
	return true
}

fn is_name_byte(b Int) Bool {
	return (
		(b >= 48 and b <= 57)
		or (b >= 97 and b <= 122)
		or (b >= 65 and b <= 90)
		or b == 95
	)
}

fn parse_group_number(name Bytes) Int? {
	var at = if not name.is_empty() and name.get(
		0
	) == 43 { 1 } else { 0 }
	if at == name.length() { return null }

	var v = 0

	while at < name.length() {
		d := name.get(at).to_int()
		if d < 48 or d > 57 { return null }

		digit := d - 48
		if v > (I64_MAX - digit) / 10 { return null }

		v = v * 10 + digit
		at += 1
	}

	return v
}

fn find_group_index(names List[String], group_count Int, key Bytes) Int {
	num := parse_group_number(key)
	if num != null { return if num < group_count { num } else { -1 } }
	if key.is_empty() { return -1 }

	for g in 1..group_count {
		if names[g].view_bytes() == key { return g }
	}
	return -1
}

fn expand_template(
	var out BytesBuilder,
	limit Int,
	raw,
	tmpl Bytes,
	slots List[Int],
	group_count Int,
	names List[String],
) Bool {
	tlen := tmpl.length()
	var at = 0

	while at < tlen {
		dollar_at := tmpl.view(at, tlen).index_of_byte(36)

		if dollar_at == null {
			if tlen > at and not append_bounded(out, tmpl.view(at, tlen), limit) { return false }
			return true
		}

		stop := at + dollar_at
		if stop > at and not append_bounded(out, tmpl.view(at, stop), limit) { return false }

		at = stop + 1

		if at < tlen and tmpl.get(at) == 36 {
			at += 1
			if not append_dollar(out, limit) { return false }

			continue
		}

		var key_start = 0
		var key_end = 0
		var next_at = at
		var found = false

		if at < tlen and tmpl.get(at) == 123 {
			close := tmpl.view(at + 1, tlen).index_of_byte(125)

			if close != null {
				close_at := at + 1 + close
				key_start = at + 1
				key_end = close_at
				next_at = close_at + 1
				found = true
			}
		} else {
			var end = at
			while end < tlen and is_name_byte(tmpl.get(end).to_int()) { end += 1 }

			if end > at {
				key_start = at
				key_end = end
				next_at = end
				found = true
			}
		}

		if not found {
			if not append_dollar(out, limit) { return false }

			continue
		}

		idx := find_group_index(names, group_count, tmpl.view(key_start, key_end))

		if idx >= 0 {
			gs := slots[idx * 2]
			ge := slots[idx * 2 + 1]
			if gs >= 0 and not append_bounded(out, raw.view(gs, ge), limit) { return false }
		}

		at = next_at
	}

	return true
}

export fn re_replace(re Regex, text, with String, expand Bool, max_bytes Int?) String! {
	if is_negative(max_bytes) { return invalid_input() }

	limit := budget_of(max_bytes)
	raw := text.view_bytes()
	len := raw.length()
	repl := with.view_bytes()
	use_template := expand and repl.index_of_byte(36) != null
	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	var out = BytesBuilder()
	var matched = false
	var copied = 0
	var pos = 0
	var prev_end = -1
	var s = 0
	var e = 0
	var group_count = 0
	var slots List[Int] = []
	var names List[String] = []

	while true {
		rc := ms_re_step(re, data, raw, pos, prev_end, s, e)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }

		if not matched {
			matched = true
			out = msrt_bytes_builder_with_capacity(len)

			if use_template {
				group_count = ms_re_slots(re)
				slots = [0].repeated(group_count * 2)
				names = List[String](reserve: group_count)
				names.append("")
				for g in 1..group_count {
					names.append(msstd_re_group_name(re, g))
				}
			}
		}

		if s > copied and not append_bounded(out, raw.view(copied, s), limit) {
			return limit_exceeded()
		}

		if use_template {
			ms_re_copy_slots(re, data, slots)
			if not expand_template(out, limit, raw, repl, slots, group_count, names) {
				return limit_exceeded()
			}
		} else if not repl.is_empty() {
			if not append_bounded(out, repl, limit) { return limit_exceeded() }
		}

		copied = e
	}

	if not matched {
		if len > limit { return limit_exceeded() }
		return ok(text.clone())
	}

	if len > copied and not append_bounded(out, raw.view(copied, len), limit) {
		return limit_exceeded()
	}

	return ok(out.build().decode_utf8() or "")
}
