// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",
	Regex from "@std/regex.ms",

	to_csize from "@std/internal/c/int.ms",
	Pcre2Code,
	Pcre2General,
	Pcre2MatchContext,
	Pcre2MatchData,
	RegexBox from "@std/internal/regex/pcre2.ms",
)

// The matching half of the PCRE2 binding: the shared state behind a compiled `Regex`,
// the cached match-data guard, the empty-match-aware scan step, and the error and
// budget helpers every public operation uses.

export I64_MAX UInt := 9223372036854775807
// A position that is absent.
export NO_POS UInt := 18446744073709551615
PCRE2_NO_UTF_CHECK := 0x40000000
PCRE2_INFO_NAMECOUNT := 17
PCRE2_INFO_NAMEENTRYSIZE := 18
PCRE2_INFO_NAMETABLE := 19

extern type ReState {
	gen Ptr[Pcre2General]?
	code Ptr[Pcre2Code]?
	ctx Ptr[Pcre2MatchContext]?
	slots UInt64
}

extern type OvPair {
	start, end Int64
}

extern fn msrt_refbox_raw(box Regex) Ptr[RegexBox]

extern fn msrt_refbox_ptr(box Regex) ConstPtr[ReState]

extern fn msrt_refbox_take_cache(box Ptr[RegexBox]) Ptr[Pcre2MatchData]?

extern fn msrt_refbox_put_cache(box Ptr[RegexBox], value Ptr[Pcre2MatchData]) UInt8

export extern fn pcre2_pattern_info_8(
	code ConstPtr[Pcre2Code],
	what UInt32,
	// ms: allow MSL143 PCRE2 writes a number or a pointer through `where`, by `what`
	where Ptr[Void]
) CInt

extern fn pcre2_match_data_create_8(
	ovec UInt32, g Ptr[Pcre2General]
) Ptr[Pcre2MatchData]?

extern fn pcre2_match_data_free_8(md Ptr[Pcre2MatchData]) Void

extern fn pcre2_match_8(
	code ConstPtr[Pcre2Code], subj ConstPtr[UInt8], len, start CSize, opts UInt32,
	md Ptr[Pcre2MatchData], mc Ptr[Pcre2MatchContext]
) CInt

// ms: allow MSL143 the caller reads the offsets as pairs or as numbers
extern fn pcre2_get_ovector_pointer_8(md Ptr[Pcre2MatchData]) ConstPtr[Void]

export fn c_u32(v Int) UInt32 {
	return v.to_uint32() or 0
}

fn re_state(re &Regex) ReState {
	return msrt_refbox_ptr(re).read()
}

export fn ms_re_slots(re &Regex) UInt {
	return re_state(re).slots
}

export fn msstd_re_group_name(re &Regex, group UInt) String {
	code := re_state(re).code
	if code == null { return "" }

	var count UInt32 = 0
	var size UInt32 = 0
	var tbl_raw Ptr[UInt8]? = null
	cptr := code.as_const()
	void pcre2_pattern_info_8(cptr, c_u32(PCRE2_INFO_NAMECOUNT), pointer_to(count))
	void pcre2_pattern_info_8(cptr, c_u32(PCRE2_INFO_NAMEENTRYSIZE), pointer_to(size))
	void pcre2_pattern_info_8(cptr, c_u32(PCRE2_INFO_NAMETABLE), pointer_to(tbl_raw))

	n := count.to_uint64()
	stride := size.to_uint64()
	tbl_nn := tbl_raw
	if n == 0 or stride <= 2 or tbl_nn == null { return "" }

	tbl ConstPtr[UInt8] := tbl_nn.as_const()
	bytes := tbl.copy(n * stride)

	for k in 0..n {
		at := k * stride
		id := (bytes[at].to_uint64() << 8) | bytes[at + 1].to_uint64()
		if id == group { return name_at(bytes, at + 2, at + stride) }
	}

	return ""
}

fn name_at(bytes &List[UInt8], from, limit UInt) String {
	var out = BytesBuilder()
	var p = from

	while p < limit and bytes[p] != 0 {
		out.append(bytes[p])
		p += 1
	}

	return out.drain().decode_utf8() or ""
}

export type ScratchGuard {
	re Ptr[RegexBox]?
	data Ptr[Pcre2MatchData]?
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

export fn borrow_guard(re &Regex) ScratchGuard {
	raw := msrt_refbox_raw(re)
	cached := msrt_refbox_take_cache(raw)
	if cached != null { return ScratchGuard(re: raw, data: cached) }

	st := re_state(re)
	gen := st.gen
	if gen == null { return ScratchGuard(re: raw, data: null) }

	md := pcre2_match_data_create_8(st.slots.to_uint32() or 0, gen)
	return ScratchGuard(re: raw, data: md)
}

fn is_budget_fault(rc CInt) Bool {
	return rc == -47 or rc == -53 or rc == -63 or rc == -48
}

fn run_pcre2_match(re &Regex, md Ptr[Pcre2MatchData], raw &Bytes, start UInt) CInt {
	st := re_state(re)
	code := st.code
	ctx := st.ctx
	if code == null or ctx == null { return -2 }

	rc := pcre2_match_8(
		code.as_const(), bytes_ptr(raw), to_csize(raw.length()), to_csize(start),
		c_u32(PCRE2_NO_UTF_CHECK), md, ctx
	)
	if rc >= 0 { return 1 }
	if rc == -1 { return 0 }
	if is_budget_fault(rc) { return -1 }

	return -2
}

export fn ms_re_has_match(re &Regex, raw &Bytes) CInt {
	guard := borrow_guard(re)
	md := guard.data
	if md == null { return -1 }

	return run_pcre2_match(re, md, raw, 0)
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
fn var Scan.step(re &Regex, data Ptr[Pcre2MatchData], raw &Bytes) CInt {
	len := raw.length()

	while self.pos <= len {
		rc := run_pcre2_match(re, data, raw, self.pos)
		if rc != 1 { return rc }

		ov_ptr ConstPtr[OvPair] := pcre2_get_ovector_pointer_8(data)
		pair := ov_ptr.read()
		s := pair.start.to_uint64() or NO_POS
		e := pair.end.to_uint64() or NO_POS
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

export fn ms_re_copy_slots(
	re &Regex, data Ptr[Pcre2MatchData], var slots &List[UInt]
) Void {
	pair_count := ms_re_slots(re)
	p ConstPtr[Int64] := pcre2_get_ovector_pointer_8(data)
	ov := p.copy(pair_count * 2)

	for i in 0..pair_count {
		k := i * 2
		slots[k] = ov[k].to_uint64() or NO_POS
		slots[k + 1] = ov[k + 1].to_uint64() or NO_POS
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

export fn budget_of(max UInt?) UInt {
	v := max
	if v != null { return v }

	return I64_MAX
}

// A zero budget accepts only a subject with no match at all.
export fn zero_budget(re &Regex, raw &Bytes) Void! {
	if ms_re_has_match(re, raw) != 0 { return limit_exceeded() }
}
