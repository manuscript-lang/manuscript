// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",
	Regex from "@std/regex.ms",
)

// The matching half of the PCRE2 binding: the shared state behind a compiled `Regex`,
// the cached match-data guard, the empty-match-aware scan step, and the error and
// budget helpers every public operation uses.

export I64_MAX := 9223372036854775807
PCRE2_NO_UTF_CHECK := 0x40000000
PCRE2_INFO_NAMECOUNT := 17
PCRE2_INFO_NAMEENTRYSIZE := 18
PCRE2_INFO_NAMETABLE := 19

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

extern fn pcre2_pattern_info_8(code ConstPtr[Void], what UInt32, where Ptr[Void]) CInt

extern fn pcre2_match_data_create_8(ovec UInt32, g Ptr[Void]) Ptr[Void]?

extern fn pcre2_match_data_free_8(md Ptr[Void]) Void

extern fn pcre2_match_8(
	code ConstPtr[Void], subj ConstPtr[UInt8], len, start CSize, opts UInt32, md,
	mc Ptr[Void]
) CInt

extern fn pcre2_get_ovector_pointer_8(md Ptr[Void]) ConstPtr[Void]

export fn c_u32(v Int) UInt32 {
	return v.to_uint32() or 0
}

export fn c_size_of(v Int) CSize {
	return v.to_uint64() or 0
}

fn re_state(re Regex) ReState {
	return msrt_refbox_ptr(re).read()
}

export fn ms_re_slots(re Regex) Int {
	return re_state(re).slots.to_int()
}

export fn msstd_re_group_name(re Regex, group Int) String {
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
		if id == group { return name_at(bytes, at + 2, at + stride) }
	}

	return ""
}

fn name_at(bytes List[UInt8], from, limit Int) String {
	var out = BytesBuilder()
	var p = from

	while p < limit and bytes[p] != 0 {
		out.append(bytes[p])
		p += 1
	}

	return out.drain_string() or ""
}

export type ScratchGuard {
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

export fn borrow_guard(re Regex) ScratchGuard {
	raw := msrt_refbox_raw(re)
	cached := msrt_refbox_take_cache(raw)
	if cached != null { return ScratchGuard(re: raw, data: cached) }

	st := re_state(re)
	gen := st.gen
	if gen == null { return ScratchGuard(re: raw, data: null) }

	md := pcre2_match_data_create_8(c_u32(st.slots.to_int()), gen)
	return ScratchGuard(re: raw, data: md)
}

fn is_budget_fault(rc CInt) Bool {
	return rc == -47 or rc == -53 or rc == -63 or rc == -48
}

fn run_pcre2_match(re Regex, md Ptr[Void], raw Bytes, start Int) CInt {
	st := re_state(re)
	code := st.code
	ctx := st.ctx
	if code == null or ctx == null { return -2 }

	rc := pcre2_match_8(
		code.as_const(), bytes_ptr(raw), c_size_of(raw.length()), c_size_of(start),
		c_u32(PCRE2_NO_UTF_CHECK), md, ctx
	)
	if rc >= 0 { return 1 }
	if rc == -1 { return 0 }
	if is_budget_fault(rc) { return -1 }

	return -2
}

export fn ms_re_has_match(re Regex, raw Bytes) CInt {
	guard := borrow_guard(re)
	md := guard.data
	if md == null { return -1 }

	return run_pcre2_match(re, md, raw, 0)
}

// The iteration state of one scan over a subject: where the next search starts, where
// the previous match ended, and the span of the match `next` last returned.
export type Scan {
	pos, prev_end, s, e Int
}

export fn new_scan() Scan {
	return Scan(pos: 0, prev_end: -1, s: 0, e: 0)
}

fn char_end(raw Bytes, pos Int) Int {
	len := raw.length()
	var step = 1
	while pos + step < len and (raw.get(pos + step).to_int() & 0xC0) == 0x80 {
		step += 1
	}
	return pos + step
}

// Advances to the next accepted match: 1 (span in `s`, `e`), 0 (none left), or a
// negative engine status. An empty match directly after the previous match is skipped.
fn var Scan.next(re Regex, data Ptr[Void], raw Bytes) CInt {
	len := raw.length()

	while self.pos <= len {
		rc := run_pcre2_match(re, data, raw, self.pos)
		if rc != 1 { return rc }

		ov_ptr ConstPtr[OvPair] := pcre2_get_ovector_pointer_8(data)
		pair := ov_ptr.read()
		s := pair.start.to_int()
		e := pair.end.to_int()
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

export fn ms_re_copy_slots(re Regex, data Ptr[Void], var slots List[Int]) Void {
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

export fn limit_exceeded[T]() T! {
	return error(Error("limit exceeded", kind: "EOVERFLOW"))
}

export fn invalid_input[T]() T! {
	return error(Error("invalid input", kind: "EINVAL"))
}

export fn engine_error[T](rc CInt) T! {
	if rc == -1 { return limit_exceeded() }
	return error(Error("regex match failed", kind: "EIO"))
}

export fn is_negative(max Int?) Bool {
	v := max
	return v != null and v < 0
}

export fn budget_of(max Int?) Int {
	v := max
	if v != null { return v }

	return I64_MAX
}

// A zero budget accepts only a subject with no match at all.
export fn zero_budget(re Regex, raw Bytes) Void! {
	if ms_re_has_match(re, raw) != 0 { return limit_exceeded() }
}
