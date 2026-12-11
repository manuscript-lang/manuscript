// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Regex from "@std/regex.ms",

	ms_regex_exec,
	ms_regex_group_name,
	ms_regex_offset,
	ms_regex_scratch from "@std/internal/abi/data.ms",
	RegexScratch from "@std/internal/abi/types.ms",
	I64_MAX, NO_POS from "@std/internal/runtime/count.ms",
)

// The matching half of the PCRE2 binding: the shared state behind a compiled `Regex`,
// the cached match-data guard, the empty-match-aware scan step, and the error and
// budget helpers every public operation uses.

export fn msstd_re_group_name(re &Regex, group UInt) String {
	return ms_regex_group_name(re, group)
}

export fn ms_re_has_match(re &Regex, raw &Bytes) Int {
	return ms_regex_exec(re, ms_regex_scratch(re), raw, 0)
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
fn var Scan.step(re &Regex, data &RegexScratch, raw &Bytes) Int {
	len := raw.length()

	while self.pos <= len {
		rc := ms_regex_exec(re, data, raw, self.pos)
		if rc != 1 { return rc }

		s := ms_regex_offset(data, 0)
		e := ms_regex_offset(data, 1)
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

export fn limit_exceeded[T]() T! {
	return error(Error("limit exceeded", kind: "EOVERFLOW"))
}

export fn invalid_input[T]() T! {
	return error(Error("invalid input", kind: "EINVAL"))
}

export fn engine_error[T](rc Int) T! {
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
