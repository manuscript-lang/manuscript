import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	panic from "@std/core.ms",

	invalid_input, limit_exceeded from "@std/internal/runtime/errors.ms",
	append_utf8 from "@std/internal/text/utf8.ms",
)

extern fn msrt_ucd_bytes() Bytes

// `text` without leading (`at_start`) and trailing (`at_end`) white space, borrowed from `text`.
export extern fn msrt_string_trim_by(hold text String, at_start, at_end Bool) &String

export extern fn msrt_string_fields(hold text String) List[&String]

// Ensures `text` owns a buffer with room for at least `bytes` total UTF-8 bytes.
export extern fn msrt_string_reserve(var text &String, bytes UInt) Void

type Utf8Rune {
	rune Int
	width UInt
}

type NormRec {
	info Int
	offset, lengths UInt
}

type ScalarSet {
	m0, m1, m2 Int
	wide List[Int]
}

export fn string_reverse_impl(hold text &String) String {
	raw := text.view_bytes()
	n := raw.length()
	if n <= 1 { return text.clone() }

	var out = BytesBuilder()
	out.reserve(n)

	if n == text.scalar_length() {
		var i = n

		while i > 0 {
			i -= 1
			out.append(raw[i])
		}
	} else {
		var end = n

		while end > 0 {
			var start = end - 1
			while start > 0 and end - start < 4 and (raw[start].to_int() & 0xC0) == 0x80 {
				start -= 1
			}
			out.append_bytes(raw.view(start, end))
			end = start
		}
	}

	return out.drain().decode_utf8() or ""
}

export fn string_scalar_values_impl(hold text &String) List[Int] {
	raw := text.view_bytes()
	n := raw.length()
	var out = List[Int](reserve: text.scalar_length())
	var at UInt = 0

	while at < n {
		b := raw[at].to_int()

		if b < 0x80 {
			out.append(b)
			at += 1
		} else {
			r := decode_rune(raw, at, n)
			out.append(r.rune)
			at += r.width
		}
	}

	return out
}

export fn string_replace_first_impl(hold text, old, rep &String) String {
	if old.is_empty() {
		if text.length() + rep.length() > 1073741824 { panic("limit exceeded") }
		return rep + text
	}

	at := text.index_of(old)
	if at == null { return text.clone() }

	total := text.length() - old.length() + rep.length()
	if total > 1073741824 { panic("limit exceeded") }

	var out = ""
	out.reserve(total)
	out += text.view(0, at)
	out += rep
	out += text.view(at + old.length(), text.length())
	return out
}

// The encoded size a lead byte announces, or 0 for a byte that leads no sequence.
fn utf8_size(b0 Int) UInt {
	if b0 >= 0xC2 and b0 <= 0xDF { return 2 }
	if b0 >= 0xE0 and b0 <= 0xEF { return 3 }
	if b0 >= 0xF0 and b0 <= 0xF4 { return 4 }

	return 0
}

// The lowest second byte a lead byte allows; the others rule out overlong forms.
fn second_low(b0 Int) Int {
	if b0 == 0xE0 { return 0xA0 }
	if b0 == 0xF0 { return 0x90 }

	return 0x80
}

// The highest second byte a lead byte allows; the others rule out surrogates and values
// past U+10FFFF.
fn second_high(b0 Int) Int {
	if b0 == 0xED { return 0x9F }
	if b0 == 0xF4 { return 0x8F }

	return 0xBF
}

// The scalar at `bytes[at]` and its width, or U+FFFD with width 1 for invalid UTF-8.
fn decode_rune(bytes &Bytes, at, n UInt) Utf8Rune {
	b0 := bytes[at].to_int()
	if b0 < 0x80 { return Utf8Rune(b0, 1) }

	size := utf8_size(b0)
	if size == 0 or at + size > n { return Utf8Rune(0xFFFD, 1) }

	b1 := bytes[at + 1].to_int()
	if b1 < second_low(b0) or b1 > second_high(b0) { return Utf8Rune(0xFFFD, 1) }

	// The lead byte marks the size with that many high one bits: 0xC0, 0xE0 or 0xF0.
	var rune = (b0 - (0x100 - (0x100 >> (size.to_int() or 0)))) * 64 + (b1 - 0x80)

	for k in 2..size {
		b := bytes[at + k].to_int()
		if b < 0x80 or b > 0xBF { return Utf8Rune(0xFFFD, 1) }

		rune = rune * 64 + (b - 0x80)
	}

	return Utf8Rune(rune, size)
}

fn decode_rune_last(bytes &Bytes, begin, end UInt) Utf8Rune {
	b := bytes[end - 1].to_int()
	if b < 0x80 { return Utf8Rune(b, 1) }

	lim := if end - begin > 4 { end - 4 } else { begin }
	var start = end - 1

	while start > lim {
		start -= 1
		if (bytes[start].to_int() & 0xC0) != 0x80 { break }
	}

	r := decode_rune(bytes, start, end)
	if start + r.width != end { return Utf8Rune(0xFFFD, 1) }

	return r
}

export fn msrt_string_from_scalars(values &List[Int]) String! {
	var out = BytesBuilder()
	out.reserve(values.length())

	for v in values {
		if v < 0 or v > 0x10FFFF or (v >= 0xD800 and v <= 0xDFFF) {
			return error(invalid_input())
		}

		append_utf8(out, v)
		if out.length() > 1073741824 {
			panic("limit exceeded")
		}
	}

	return ok(out.build().decode_utf8() or "")
}

fn build_scalar_set(members &Bytes) ScalarSet {
	var m0 = 0
	var m1 = 0
	var m2 = 0
	var wide = List[Int]()
	var at UInt = 0
	n := members.length()

	while at < n {
		b := members[at].to_int()

		if b < 48 {
			m0 = m0 | (1 << b)
			at += 1
		} else if b < 96 {
			m1 = m1 | (1 << (b - 48))
			at += 1
		} else if b < 128 {
			m2 = m2 | (1 << (b - 96))
			at += 1
		} else {
			r := decode_rune(members, at, n)
			wide.append(r.rune)
			at += r.width
		}
	}

	return ScalarSet(m0, m1, m2, wide)
}

fn set_has_ascii(s &ScalarSet, b Int) Bool {
	if b < 48 { return (s.m0 & (1 << b)) != 0 }
	if b < 96 { return (s.m1 & (1 << (b - 48))) != 0 }

	return (s.m2 & (1 << (b - 96))) != 0
}

fn set_has(s &ScalarSet, scalar Int) Bool {
	if scalar < 128 { return set_has_ascii(s, scalar) }
	return s.wide.contains(scalar)
}

// The offset of the first ASCII byte of `tb` in `set`, or null; other bytes never
// match.
fn index_any_ascii(tb &Bytes, ss &ScalarSet) UInt? {
	for at in 0..tb.length() {
		b := tb[at].to_int()
		if b < 128 and set_has_ascii(ss, b) { return at }
	}

	return null
}

// Byte offset of the first scalar of `text` that occurs in `set`, or null.
export fn msrt_string_index_any(text, set &String) UInt? {
	if text.is_empty() or set.is_empty() { return null }

	tb := text.view_bytes()
	ss := build_scalar_set(set.view_bytes())
	if ss.wide.is_empty() { return index_any_ascii(tb, ss) }

	n := tb.length()
	var at UInt = 0

	while at < n {
		r := decode_rune(tb, at, n)
		if set_has(ss, r.rune) { return at }

		at += r.width
	}

	return null
}

// The offset after the leading scalars of `tb[begin..end]` that are in `ss`.
fn trim_start_offset(tb &Bytes, ss &ScalarSet, begin, end UInt) UInt {
	var at = begin

	while at < end {
		r := decode_rune(tb, at, end)
		if not set_has(ss, r.rune) { break }

		at += r.width
	}

	return at
}

// The offset where the trailing scalars of `tb[begin..end]` that are in `ss` begin.
fn trim_end_offset(tb &Bytes, ss &ScalarSet, begin, end UInt) UInt {
	var at = end

	while at > begin {
		r := decode_rune_last(tb, begin, at)
		if not set_has(ss, r.rune) { break }

		at -= r.width
	}

	return at
}

// Text without the scalars of `set` at the start and, as selected, the end.
export fn msrt_string_trim_chars(text, set &String, from_start, from_end Bool) String {
	if text.is_empty() or set.is_empty() { return text.clone() }

	tb := text.view_bytes()
	ss := build_scalar_set(set.view_bytes())
	begin := if from_start { trim_start_offset(tb, ss, 0, tb.length()) } else { 0 }
	end := if from_end { trim_end_offset(tb, ss, begin, tb.length()) } else { tb.length() }
	return text.view(begin, end).clone()
}

fn ucd_norm(ucd &Bytes, scalar Int) NormRec {
	code := scalar.to_uint64() or 0
	top := ucd[92550 + code / 512].to_uint64()
	mid_at := top * 32 + ((code / 16) % 32)
	mid := ucd.uint16_le(14952 + mid_at * 2).get_or(0).to_uint64()
	leaf_at := mid * 16 + (code % 16)
	idx := ucd.uint16_le(19752 + leaf_at * 2).get_or(0).to_uint64()
	base := 40200 + idx * 6
	return NormRec(
		ucd.uint16_le(base).get_or(0).to_int(),
		ucd.uint16_le(base + 2).get_or(0).to_uint64(),
		ucd.uint16_le(base + 4).get_or(0).to_uint64()
	)
}

// The Hangul composition of `first` and `second` (0 when they do not compose), or null
// when neither is a Hangul jamo or syllable that composes.
fn hangul_compose(first, second Int) Int? {
	leading := first - 0x1100

	if leading >= 0 and leading < 19 {
		vowel := second - 0x1161
		if vowel >= 0 and vowel < 21 { return 0xAC00 + (leading * 21 + vowel) * 28 }

		return 0
	}

	syllable := first - 0xAC00
	if syllable < 0 or syllable >= 11172 or syllable % 28 != 0 { return null }

	trailing := second - 0x11A7
	if trailing > 0 and trailing < 28 { return first + trailing }

	return 0
}

// The composition of `first` and `second` from the table, or 0.
fn table_compose(ucd &Bytes, first, second Int) Int {
	key := (first.to_uint64() or 0) * 2097152 + (second.to_uint64() or 0)
	var low UInt = 0
	var high UInt = 961

	while low < high {
		mid := low + (high - low) / 2

		if ucd.uint64_le(mid * 8).get_or(0) < key {
			low = mid + 1
		} else {
			high = mid
		}
	}

	if low < 961 and ucd.uint64_le(low * 8).get_or(0) == key {
		return ucd.uint32_le(7688 + low * 4).get_or(0).to_int()
	}

	return 0
}

fn compose_pair(ucd &Bytes, first, second Int) Int {
	hangul := hangul_compose(first, second)
	if hangul != null { return hangul }

	return table_compose(ucd, first, second)
}

// Sorts a short run of marks by combining class with an insertion sort.
fn insertion_sort_marks(var scalars, infos &List[Int], from, to UInt) Void {
	for i in from + 1..to {
		sc := scalars[i]
		inf := infos[i]
		ccc := inf % 256
		var at UInt = i

		while at > from and (infos[at - 1] % 256) > ccc {
			scalars[at] = scalars[at - 1]
			infos[at] = infos[at - 1]
			at -= 1
		}

		scalars[at] = sc
		infos[at] = inf
	}
}

fn sort_marks(var scalars, infos &List[Int], from, to UInt) Void {
	if to - from <= 32 { return insertion_sort_marks(scalars, infos, from, to) }

	count := to - from
	var copy_s = List[Int](reserve: count)
	var copy_i = List[Int](reserve: count)

	for i in from..to {
		copy_s.append(scalars[i])
		copy_i.append(infos[i])
	}

	var starts = List[UInt](reserve: 257)
	for _i in 0..257 { starts.append(0) }

	for i in 0..count {
		k := ((copy_i[i] % 256).to_uint64() or 0) + 1
		starts[k] += 1
	}

	for c in 0..starts.length() - 1 {
		starts[c + 1] = starts[c + 1] + starts[c]
	}

	for i in 0..count {
		c := (copy_i[i] % 256).to_uint64() or 0
		place := starts[c]
		starts[c] = place + 1
		scalars[from + place] = copy_s[i]
		infos[from + place] = copy_i[i]
	}
}

fn reorder_segment(var scalars, infos &List[Int]) Void {
	var at UInt = 0
	n := scalars.length()

	while at < n {
		if infos[at] % 256 == 0 {
			at += 1
			continue
		}

		var end = at + 1
		while end < n and infos[end] % 256 != 0 { end += 1 }
		sort_marks(scalars, infos, at, end)
		at = end
	}
}

fn compose_segment(ucd &Bytes, var scalars, infos &List[Int]) Void {
	var written UInt = 0
	var starter UInt = 0
	var has_starter = false
	var last_class = 0

	for read in 0..scalars.length() {
		sc := scalars[read]
		inf := infos[read]
		cls := inf % 256

		if (
			has_starter and (last_class < cls or last_class == 0)
			and (infos[starter] & 4096) != 0 and (inf & 8192) != 0
		) {
			comp := compose_pair(ucd, scalars[starter], sc)

			if comp != 0 {
				scalars[starter] = comp
				infos[starter] = ucd_norm(ucd, comp).info
				continue
			}
		}

		if cls == 0 {
			starter = written
			has_starter = true
		}

		last_class = cls
		scalars[written] = sc
		infos[written] = inf
		written += 1
	}

	scalars.truncate(written)
	infos.truncate(written)
}

// The state of one normalization: the output so far, and the scalars of the segment
// being reordered and composed, with their `ucd_norm` info.
type Normalizer {
	ucd Bytes
	compose, compat Bool
	limit UInt
	out BytesBuilder
	scalars, infos List[Int]
}

// Reorders and composes the segment and appends it to the output, failing past `limit`.
fn var Normalizer.flush() Void! {
	if self.scalars.length() > 1 {
		reorder_segment(self.scalars, self.infos)
		if self.compose { compose_segment(self.ucd, self.scalars, self.infos) }
	}

	for sc in self.scalars {
		append_utf8(self.out, sc)
		if self.out.length() > self.limit { return error(limit_exceeded()) }
	}

	self.scalars.truncate(0)
	self.infos.truncate(0)
}

// Adds a scalar to the segment, ending the segment first when it starts a new one.
fn var Normalizer.push(scalar, info Int) Void! {
	if info % 256 == 0 and not (self.compose and (info & 8192) != 0) { self.flush()? }
	self.scalars.append(scalar)
	self.infos.append(info)
}

// Adds a precomposed Hangul syllable as its jamo.
fn var Normalizer.push_hangul(hangul Int) Void! {
	trailing := hangul % 28
	l := 0x1100 + hangul / 588
	v := 0x1161 + (hangul % 588) / 28
	parts := if trailing == 0 { [l, v] } else { [l, v, 0x11A7 + trailing] }
	for part in parts {
		self.push(part, ucd_norm(self.ucd, part).info)?
	}
}

// The UTF-16 unit at `at` of the decomposition table.
fn Normalizer.unit(at UInt) Int {
	return self.ucd.uint16_le(63558 + at * 2).get_or(0).to_int()
}

// Adds the `units` UTF-16 units of the decomposition of `scalar` that start at `off`.
fn var Normalizer.push_decomposed(scalar Int, rec &NormRec, off, units UInt) Void! {
	var ui UInt = 0

	while ui < units {
		var unit = self.unit(off + ui)

		if unit >= 0xD800 and unit < 0xDC00 {
			ui += 1
			unit = 0x10000 + (unit - 0xD800) * 1024 + (self.unit(off + ui) - 0xDC00)
		}

		inf := if unit == scalar { rec.info } else { ucd_norm(self.ucd, unit).info }
		self.push(unit, inf)?
		ui += 1
	}
}

// Adds one scalar, decomposed as the form requires.
fn var Normalizer.add_scalar(scalar Int) Void! {
	hangul := scalar - 0xAC00
	if hangul >= 0 and hangul < 11172 { return self.push_hangul(hangul) }

	rec := ucd_norm(self.ucd, scalar)
	canon_u := rec.lengths % 16
	compat_u := rec.lengths / 16
	use_compat := self.compat and compat_u != 0
	off := if use_compat { rec.offset + canon_u } else { rec.offset }
	units := if use_compat { compat_u } else { canon_u }
	if units == 0 { return self.push(scalar, rec.info) }

	return self.push_decomposed(scalar, rec, off, units)
}

// Copies an ASCII run of `tb` at `at` straight to the output, keeping the last byte of
// a run that a later mark may follow; returns the bytes copied.
fn var Normalizer.copy_ascii(tb &Bytes, at UInt) UInt! {
	n := tb.length()
	var run_end = at + 1
	while run_end < n and tb[run_end] < 128 { run_end += 1 }

	direct := if run_end == n { run_end - at } else { run_end - at - 1 }
	if direct == 0 { return ok(0) }

	self.flush()?
	self.out.append_bytes(tb.view(at, at + direct))
	if self.out.length() > self.limit { return error(limit_exceeded()) }

	return ok(direct)
}

// Normalizes the scalar or ASCII run at `tb[at]`; returns the bytes consumed.
fn var Normalizer.consume(tb &Bytes, at UInt) UInt! {
	if tb[at] < 128 {
		direct := self.copy_ascii(tb, at)?
		if direct > 0 { return ok(direct) }
	}

	r := decode_rune(tb, at, tb.length())
	self.add_scalar(r.rune)?
	return ok(r.width)
}

// The `ucd_norm` info bits that mark a scalar as not already normalized in a form.
fn quick_check_mask(kind Int) Int {
	if kind == 0 { return 1024 }
	if kind == 1 { return 256 }
	if kind == 2 { return 2048 }

	return 512
}

// True when `tb` from `start` on (after an ASCII prefix) is already in the form.
fn is_normalized(ucd, tb &Bytes, start UInt, kind Int) Bool {
	not_yes := quick_check_mask(kind)
	n := tb.length()
	var prev = 0
	var at = start

	while at < n {
		if tb[at] < 128 {
			prev = 0
			at += 1
			continue
		}

		r := decode_rune(tb, at, n)
		if r.rune == 0xFFFD and r.width == 1 { return false }

		inf := ucd_norm(ucd, r.rune).info
		cls := inf % 256
		if (inf & not_yes) != 0 or (cls != 0 and cls < prev) { return false }

		prev = cls
		at += r.width
	}

	return true
}

// The length of the ASCII prefix of `tb`.
fn ascii_prefix(tb &Bytes) UInt {
	var at UInt = 0
	while at < tb.length() and tb[at] < 128 { at += 1 }
	return at
}

// The text itself when it fits `max_bytes`, else a limit error.
fn within_limit(text &String, max_bytes UInt?) String! {
	if max_bytes != null and text.length() > max_bytes {
		return error(limit_exceeded())
	}
	return ok(text.clone())
}

// A normalizer for the form code `kind`, whose output may not pass `max_bytes`.
fn new_normalizer(ucd Bytes, kind Int, max_bytes UInt?) Normalizer {
	return Normalizer(
		ucd: ucd, compose: kind == 0 or kind == 2, compat: kind == 2 or kind == 3,
		limit: (max_bytes or 1073741824).min(1073741824), out: BytesBuilder(),
		scalars: [], infos: []
	)
}

// Normalizes `text` using a form code (0 NFC, 1 NFD, 2 NFKC, 3 NFKD).
export fn msrt_string_normalize_kind(text &String, kind Int, max_bytes UInt?) String! {
	tb := text.view_bytes()
	ascii_end := ascii_prefix(tb)
	ucd := msrt_ucd_bytes()
	if ascii_end == tb.length() or is_normalized(ucd, tb, ascii_end, kind) {
		return within_limit(text, max_bytes)
	}

	var nz = new_normalizer(ucd, kind, max_bytes)
	var at UInt = 0
	while at < tb.length() {
		at += nz.consume(tb, at)?
	}
	nz.flush()?
	return ok(nz.out.build().decode_utf8() or "")
}
