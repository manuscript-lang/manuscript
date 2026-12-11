// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	Regex from "@std/regex.ms",

	msrt_bytes_builder_with_capacity from "@std/internal/encoding/encoding.ms",
	I64_MAX,
	NO_POS,
	borrow_guard,
	budget_of,
	engine_error,
	limit_exceeded,
	ms_re_copy_slots,
	ms_re_slots,
	msstd_re_group_name,
	new_scan from "@std/internal/regex/engine.ms",
	Pcre2MatchData from "@std/internal/regex/pcre2.ms",
)

// Replacement over a compiled `Regex`, with optional `$name` / `${name}` expansion of
// capture groups into a bounded output.

STRING_MAX_LENGTH UInt := 2147483647

fn append_bounded(var out &BytesBuilder, chunk &Bytes, limit UInt) Bool {
	add := chunk.length()
	cur := out.length()
	if add > limit - cur or add > STRING_MAX_LENGTH - cur { return false }

	out.append_bytes(chunk)
	return true
}

fn append_dollar(var out &BytesBuilder, limit UInt) Bool {
	cur := out.length()
	if 1 > limit - cur or 1 > STRING_MAX_LENGTH - cur { return false }

	out.append(36)
	return true
}

fn is_name_byte(b Int) Bool {
	return (
		(b >= 48 and b <= 57) or (b >= 97 and b <= 122) or (b >= 65 and b <= 90)
		or b == 95
	)
}

fn parse_group_number(name &Bytes) UInt? {
	var at UInt = 0
	if not name.is_empty() and name.get(0) == 43 { at = 1 }
	if at == name.length() { return null }

	var v UInt = 0

	while at < name.length() {
		d := name.get(at)
		if d < 48 or d > 57 { return null }

		digit := d.to_uint64() - 48
		if v > (I64_MAX - digit) / 10 { return null }

		v = v * 10 + digit
		at += 1
	}

	return v
}

// The capture state a template expands against; `group_count` is 0 when the
// replacement has no template to expand.
type Expansion {
	group_count UInt
	slots List[UInt]
	names List[String]
}

fn no_expansion() Expansion {
	return Expansion(group_count: 0, slots: [], names: [])
}

fn expansion_for(re &Regex) Expansion {
	group_count := ms_re_slots(re)
	var names = List[String](reserve: group_count)
	names.append("")
	for g in 1..group_count {
		names.append(msstd_re_group_name(re, g))
	}

	var cell List[UInt] = [0]
	return Expansion(
		group_count: group_count, slots: cell.repeated(group_count * 2), names: names
	)
}

fn find_group_index(ex &Expansion, key &Bytes) UInt {
	num := parse_group_number(key)
	if num != null { return if num < ex.group_count { num } else { NO_POS } }
	if key.is_empty() { return NO_POS }

	for g in 1..ex.group_count {
		if ex.names[g].view_bytes() == key { return g }
	}
	return NO_POS
}

// Where a `$` reference found at `at` (just past the `$`) names its group.
type KeySpan {
	found Bool
	start, end, next UInt
}

fn no_key(next UInt) KeySpan {
	return KeySpan(found: false, start: 0, end: 0, next: next)
}

fn dollar_key(tmpl &Bytes, at UInt) KeySpan {
	tlen := tmpl.length()
	if at < tlen and tmpl.get(at) == 36 { return no_key(at + 1) }

	if at < tlen and tmpl.get(at) == 123 {
		close := tmpl.view(at + 1, tlen).index_of_byte(125)
		if close == null { return no_key(at) }

		close_at := at + 1 + close
		return KeySpan(found: true, start: at + 1, end: close_at, next: close_at + 1)
	}

	var end = at
	while end < tlen and is_name_byte(tmpl.get(end).to_int()) { end += 1 }
	if end == at { return no_key(at) }

	return KeySpan(found: true, start: at, end: end, next: end)
}

fn append_group(
	var out &BytesBuilder, limit UInt, raw, key &Bytes, ex &Expansion
) Bool {
	idx := find_group_index(ex, key)
	if idx == NO_POS { return true }

	gs := ex.slots[idx * 2]
	ge := ex.slots[idx * 2 + 1]
	if gs == NO_POS { return true }

	return append_bounded(out, raw.view(gs, ge), limit)
}

fn expand_template(
	var out &BytesBuilder, limit UInt, raw, tmpl &Bytes, ex &Expansion
) Bool {
	tlen := tmpl.length()
	var at UInt = 0

	while at < tlen {
		dollar_at := tmpl.view(at, tlen).index_of_byte(36)
		if dollar_at == null { return append_bounded(out, tmpl.view(at, tlen), limit) }

		stop := at + dollar_at
		if stop > at and not append_bounded(out, tmpl.view(at, stop), limit) {
			return false
		}

		key := dollar_key(tmpl, stop + 1)

		if not key.found {
			if not append_dollar(out, limit) { return false }

			at = key.next
			continue
		}

		if not append_group(out, limit, raw, tmpl.view(key.start, key.end), ex) {
			return false
		}

		at = key.next
	}

	return true
}

// The output being built: the subject copied so far, the budget, and the expansion.
type Replacement {
	out BytesBuilder
	limit, copied UInt
	ex Expansion
	matched Bool
}

// Appends the subject text before the match `s..e`; the match itself is then skipped.
fn var Replacement.copy_before(raw &Bytes, s, e UInt) Bool {
	if s > self.copied {
		if not append_bounded(self.out, raw.view(self.copied, s), self.limit) {
			return false
		}
	}
	self.copied = e
	return true
}

// Appends the replacement for the match whose slots `data` holds.
fn var Replacement.emit(re &Regex, data Ptr[Pcre2MatchData], raw, repl &Bytes) Bool {
	if self.ex.group_count > 0 {
		ms_re_copy_slots(re, data, self.ex.slots)
		return expand_template(self.out, self.limit, raw, repl, self.ex)
	}

	if repl.is_empty() { return true }

	return append_bounded(self.out, repl, self.limit)
}

// Replaces every match of `re` in `raw`, expanding `$` references when `use_template`.
fn var Replacement.run(
	re &Regex, data Ptr[Pcre2MatchData], raw, repl &Bytes, use_template Bool
) Void! {
	var sc = new_scan()

	while true {
		rc := sc.step(re, data, raw)
		if rc == 0 { break }
		if rc < 0 { return engine_error(rc) }

		if not self.matched {
			self.matched = true
			self.out = msrt_bytes_builder_with_capacity(raw.length())
			if use_template { self.ex = expansion_for(re) }
		}

		if not self.copy_before(raw, sc.s, sc.e) { return limit_exceeded() }
		if not self.emit(re, data, raw, repl) { return limit_exceeded() }
	}
}

export fn re_replace(
	re &Regex, text, with &String, expand Bool, max_bytes UInt?
) String! {
	limit := budget_of(max_bytes)
	raw := text.view_bytes()
	len := raw.length()
	repl := with.view_bytes()
	use_template := expand and repl.index_of_byte(36) != null
	guard := borrow_guard(re)
	data := guard.data
	if data == null { return limit_exceeded() }

	var rep = Replacement(
		out: BytesBuilder(), limit: limit, copied: 0, ex: no_expansion(), matched: false
	)
	rep.run(re, data, raw, repl, use_template)?

	if not rep.matched {
		if len > limit { return limit_exceeded() }
		return ok(text.clone())
	}

	if len > rep.copied {
		if not append_bounded(rep.out, raw.view(rep.copied, len), limit) {
			return limit_exceeded()
		}
	}
	return ok(rep.out.build().decode_utf8() or "")
}
