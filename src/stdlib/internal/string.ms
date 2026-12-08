import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	panic from "@std/core.ms",
)

extern fn msrt_ucd_bytes() Bytes

export extern fn msrt_string_fields(hold text String) List[&String]

// Ensures `text` owns a buffer with room for at least `bytes` total UTF-8 bytes.
export extern fn msrt_string_reserve(var text String, bytes Int) Void

type Utf8Rune {
	rune, width Int
}

type NormRec {
	info, offset, lengths Int
}

type ScalarSet {
	m0, m1, m2 Int
	wide List[Int]
}

export fn string_reverse_impl(hold text String) String {
	raw := text.view_bytes()
	n := raw.length()
	if n <= 1 { return text.clone() }

	var out = BytesBuilder()
	out.reserve(n)

	if n == text.scalar_length() {
		var i = n - 1

		while i >= 0 {
			out.append(raw[i])
			i -= 1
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

	return out.drain_string() or ""
}

export fn string_scalar_values_impl(hold text String) List[Int] {
	raw := text.view_bytes()
	n := raw.length()
	var out = List[Int](reserve: text.scalar_length())
	var at = 0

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

export fn string_replace_first_impl(hold text, old, rep String) String {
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

fn decode_rune(bytes Bytes, at, n Int) Utf8Rune {
	b0 := bytes[at].to_int()
	if b0 < 0x80 { return Utf8Rune(b0, 1) }

	if b0 >= 0xC2 and b0 <= 0xDF {
		if at + 1 < n {
			b1 := bytes[at + 1].to_int()
			if b1 >= 0x80 and b1 <= 0xBF {
				return Utf8Rune((b0 - 0xC0) * 64 + (b1 - 0x80), 2)
			}
		}

		return Utf8Rune(0xFFFD, 1)
	}

	if b0 >= 0xE0 and b0 <= 0xEF {
		lo := if b0 == 0xE0 { 0xA0 } else { 0x80 }
		hi := if b0 == 0xED { 0x9F } else { 0xBF }

		if at + 2 < n {
			b1 := bytes[at + 1].to_int()
			b2 := bytes[at + 2].to_int()
			if b1 >= lo and b1 <= hi and b2 >= 0x80 and b2 <= 0xBF {
				return Utf8Rune((b0 - 0xE0) * 4096 + (b1 - 0x80) * 64 + (b2 - 0x80), 3)
			}
		}

		return Utf8Rune(0xFFFD, 1)
	}

	if b0 >= 0xF0 and b0 <= 0xF4 {
		lo := if b0 == 0xF0 { 0x90 } else { 0x80 }
		hi := if b0 == 0xF4 { 0x8F } else { 0xBF }

		if at + 3 < n {
			b1 := bytes[at + 1].to_int()
			b2 := bytes[at + 2].to_int()
			b3 := bytes[at + 3].to_int()
			if (
				b1 >= lo
				and b1 <= hi
				and b2 >= 0x80
				and b2 <= 0xBF
				and b3 >= 0x80
				and b3 <= 0xBF
			) {
				return Utf8Rune(
					(b0 - 0xF0) * 262144 + (b1 - 0x80) * 4096 + (
						b2
						- 0x80
					) * 64 + (b3 - 0x80),
					4,
				)
			}
		}

		return Utf8Rune(0xFFFD, 1)
	}

	return Utf8Rune(0xFFFD, 1)
}

fn decode_rune_last(bytes Bytes, begin, end Int) Utf8Rune {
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

fn append_utf8(var out BytesBuilder, scalar Int) Void {
	if scalar < 0x80 {
		out.append(scalar.to_uint8() or 0)
		return
	}

	if scalar < 0x800 {
		out.append((0xC0 + scalar / 64).to_uint8() or 0)
		out.append((0x80 + scalar % 64).to_uint8() or 0)
		return
	}

	if scalar < 0x10000 {
		out.append((0xE0 + scalar / 4096).to_uint8() or 0)
		out.append((0x80 + (scalar / 64) % 64).to_uint8() or 0)
		out.append((0x80 + scalar % 64).to_uint8() or 0)
		return
	}

	out.append((0xF0 + scalar / 262144).to_uint8() or 0)
	out.append((0x80 + (scalar / 4096) % 64).to_uint8() or 0)
	out.append((0x80 + (scalar / 64) % 64).to_uint8() or 0)
	out.append((0x80 + scalar % 64).to_uint8() or 0)
}

export fn msrt_string_from_scalars(values List[Int]) String! {
	var out = BytesBuilder()
	out.reserve(values.length())

	for v in values {
		if v < 0 or v > 0x10FFFF or (v >= 0xD800 and v <= 0xDFFF) {
			return error(Error("invalid input", kind: "EINVAL"))
		}

		append_utf8(out, v)
		if out.length() > 1073741824 {
			panic("limit exceeded")
		}
	}

	return ok(out.build().into_string() or "")
}

fn build_scalar_set(members Bytes) ScalarSet {
	var m0 = 0
	var m1 = 0
	var m2 = 0
	var wide = List[Int]()
	var at = 0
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

fn set_has_ascii(s ScalarSet, b Int) Bool {
	if b < 48 { return (s.m0 & (1 << b)) != 0 }
	if b < 96 { return (s.m1 & (1 << (b - 48))) != 0 }

	return (s.m2 & (1 << (b - 96))) != 0
}

fn set_has(s ScalarSet, scalar Int) Bool {
	if scalar < 128 { return set_has_ascii(s, scalar) }
	return s.wide.contains(scalar)
}

// Byte offset of the first scalar of `text` that occurs in `set`, or null.
export fn msrt_string_index_any(text, set String) Int? {
	if text.is_empty() or set.is_empty() { return null }

	tb := text.view_bytes()
	sb := set.view_bytes()
	ss := build_scalar_set(sb)
	n := tb.length()
	var at = 0

	if ss.wide.is_empty() {
		while at < n {
			b := tb[at].to_int()
			if b < 128 and set_has_ascii(ss, b) { return at }

			at += 1
		}

		return null
	}

	while at < n {
		b := tb[at].to_int()

		if b < 128 {
			if set_has_ascii(ss, b) { return at }

			at += 1
		} else {
			r := decode_rune(tb, at, n)
			if ss.wide.contains(r.rune) { return at }

			at += r.width
		}
	}

	return null
}

// Text without the scalars of `set` at the start and, as selected, the end.
export fn msrt_string_trim_chars(text, set String, from_start, from_end Bool) String {
	if text.is_empty() or set.is_empty() { return text.clone() }

	tb := text.view_bytes()
	ss := build_scalar_set(set.view_bytes())
	var begin = 0
	var end = tb.length()

	while from_start and begin < end {
		b := tb[begin].to_int()

		if b < 128 {
			if not set_has_ascii(ss, b) { break }

			begin += 1
		} else {
			r := decode_rune(tb, begin, end)
			if not set_has(ss, r.rune) { break }

			begin += r.width
		}
	}

	while from_end and end > begin {
		b := tb[end - 1].to_int()

		if b < 128 {
			if not set_has_ascii(ss, b) { break }

			end -= 1
		} else {
			r := decode_rune_last(tb, begin, end)
			if not set_has(ss, r.rune) { break }

			end -= r.width
		}
	}

	return text.view(begin, end).clone()
}

fn ucd_norm(ucd Bytes, scalar Int) NormRec {
	top := ucd[92550 + scalar / 512].to_int()
	mid_at := top * 32 + ((scalar / 16) % 32)
	mid := ucd.uint16_le(14952 + mid_at * 2).get_or(0).to_int()
	leaf_at := mid * 16 + (scalar % 16)
	idx := ucd.uint16_le(19752 + leaf_at * 2).get_or(0).to_int()
	base := 40200 + idx * 6
	return NormRec(
		ucd.uint16_le(base).get_or(0).to_int(),
		ucd.uint16_le(base + 2).get_or(0).to_int(),
		ucd.uint16_le(base + 4).get_or(0).to_int(),
	)
}

fn compose_pair(ucd Bytes, first, second Int) Int {
	leading := first - 0x1100

	if leading >= 0 and leading < 19 {
		vowel := second - 0x1161
		if vowel >= 0 and vowel < 21 {
			return 0xAC00 + (leading * 21 + vowel) * 28
		}

		return 0
	}

	syllable := first - 0xAC00

	if syllable >= 0 and syllable < 11172 and syllable % 28 == 0 {
		trailing := second - 0x11A7
		if trailing > 0 and trailing < 28 { return first + trailing }

		return 0
	}

	key := (first.to_uint64() or 0) * 2097152 + (second.to_uint64() or 0)
	var low = 0
	var high = 961

	while low < high {
		mid := low + (high - low) / 2
		mid_key := ucd.uint64_le(mid * 8).get_or(0)

		if mid_key < key {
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

fn sort_marks(var scalars, infos List[Int], from, to Int) Void {
	if to - from <= 32 {
		for i in from + 1..to {
			sc := scalars[i]
			inf := infos[i]
			ccc := inf % 256
			var at = i

			while at > from and (infos[at - 1] % 256) > ccc {
				scalars[at] = scalars[at - 1]
				infos[at] = infos[at - 1]
				at -= 1
			}

			scalars[at] = sc
			infos[at] = inf
		}

		return
	}

	count := to - from
	var copy_s = List[Int](reserve: count)
	var copy_i = List[Int](reserve: count)

	for i in from..to {
		copy_s.append(scalars[i])
		copy_i.append(infos[i])
	}

	var starts = List[Int](reserve: 257)
	for _i in 0..257 { starts.append(0) }

	for i in 0..count {
		k := (copy_i[i] % 256) + 1
		starts[k] += 1
	}

	for c in 0..256 {
		starts[c + 1] = starts[c + 1] + starts[c]
	}

	for i in 0..count {
		c := copy_i[i] % 256
		place := starts[c]
		starts[c] = place + 1
		scalars[from + place] = copy_s[i]
		infos[from + place] = copy_i[i]
	}
}

fn reorder_segment(var scalars, infos List[Int]) Void {
	var at = 0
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

fn compose_segment(ucd Bytes, var scalars, infos List[Int]) Void {
	var written = 0
	var starter = -1
	var last_class = 0

	for read in 0..scalars.length() {
		sc := scalars[read]
		inf := infos[read]
		cls := inf % 256

		if (
			starter >= 0
			and (last_class < cls or last_class == 0)
			and (infos[starter] & 4096) != 0
			and (inf & 8192) != 0
		) {
			comp := compose_pair(ucd, scalars[starter], sc)

			if comp != 0 {
				scalars[starter] = comp
				infos[starter] = ucd_norm(ucd, comp).info
				continue
			}
		}

		if cls == 0 { starter = written }
		last_class = cls
		scalars[written] = sc
		infos[written] = inf
		written += 1
	}

	scalars.truncate(written)
	infos.truncate(written)
}

fn flush_segment(
	ucd Bytes,
	compose_mode Bool,
	limit Int,
	var scalars,
	infos List[Int],
	var out BytesBuilder,
) Bool {
	if scalars.length() > 1 {
		reorder_segment(scalars, infos)
		if compose_mode { compose_segment(ucd, scalars, infos) }
	}

	for sc in scalars {
		append_utf8(out, sc)
		if out.length() > limit { return false }
	}

	scalars.truncate(0)
	infos.truncate(0)
	return true
}

// Normalizes `text` using a form code (0 NFC, 1 NFD, 2 NFKC, 3 NFKD).
export fn msrt_string_normalize_kind(text String, kind Int, max_bytes Int?) String! {
	if max_bytes != null and max_bytes < 0 {
		return error(Error("invalid input", kind: "EINVAL"))
	}

	tb := text.view_bytes()
	n := tb.length()
	var ascii_end = 0
	while ascii_end < n and tb[ascii_end] < 128 { ascii_end += 1 }

	if ascii_end == n {
		if max_bytes != null and n > max_bytes {
			return error(Error("limit exceeded", kind: "EOVERFLOW"))
		}
		return ok(text.clone())
	}

	ucd := msrt_ucd_bytes()
	compat_mode := kind == 2 or kind == 3
	compose_mode := kind == 0 or kind == 2
	not_yes := if kind == 0 {
		1024
	} else if kind == 1 {
		256
	} else if kind == 2 {
		2048
	} else {
		512
	}
	var prev = 0
	var at = ascii_end
	var already = true

	while at < n {
		if tb[at] < 128 {
			prev = 0
			at += 1
			continue
		}

		r := decode_rune(tb, at, n)

		if r.rune == 0xFFFD and r.width == 1 {
			already = false
			break
		}

		inf := ucd_norm(ucd, r.rune).info
		cls := inf % 256

		if (inf & not_yes) != 0 or (cls != 0 and cls < prev) {
			already = false
			break
		}

		prev = cls
		at += r.width
	}

	if already {
		if max_bytes != null and n > max_bytes {
			return error(Error("limit exceeded", kind: "EOVERFLOW"))
		}
		return ok(text.clone())
	}

	var limit = 1073741824
	if max_bytes != null and max_bytes < limit {
		limit = max_bytes
	}

	var out = BytesBuilder()
	var seg_scalars = List[Int]()
	var seg_infos = List[Int]()
	at = 0

	while at < n {
		if tb[at] < 128 {
			var run_end = at + 1
			while run_end < n and tb[run_end] < 128 { run_end += 1 }

			direct := if run_end == n { run_end - at } else { run_end - at - 1 }

			if direct > 0 {
				if not flush_segment(
					ucd,
					compose_mode,
					limit,
					seg_scalars,
					seg_infos,
					out,
				) {
					return error(Error("limit exceeded", kind: "EOVERFLOW"))
				}

				out.append_bytes(tb.view(at, at + direct))
				if out.length() > limit {
					return error(Error("limit exceeded", kind: "EOVERFLOW"))
				}

				at += direct
				continue
			}
		}

		r := decode_rune(tb, at, n)
		scalar := r.rune
		at += r.width

		hangul := scalar - 0xAC00

		if hangul >= 0 and hangul < 11172 {
			trailing := hangul % 28
			l := 0x1100 + hangul / 588
			v := 0x1161 + (hangul % 588) / 28

			for part in if trailing == 0 { [l, v] } else { [l, v, 0x11A7 + trailing] } {
				inf := ucd_norm(ucd, part).info
				if (inf % 256) == 0 and not (compose_mode and (inf & 8192) != 0) {
					if not flush_segment(
						ucd,
						compose_mode,
						limit,
						seg_scalars,
						seg_infos,
						out,
					) {
						return error(Error("limit exceeded", kind: "EOVERFLOW"))
					}
				}
				seg_scalars.append(part)
				seg_infos.append(inf)
			}

			continue
		}

		rec := ucd_norm(ucd, scalar)
		canon_u := rec.lengths % 16
		compat_u := rec.lengths / 16
		use_compat := compat_mode and compat_u != 0
		off := if use_compat { rec.offset + canon_u } else { rec.offset }
		units := if use_compat { compat_u } else { canon_u }

		if units == 0 {
			if (rec.info % 256) == 0 and not (compose_mode and (rec.info & 8192) != 0) {
				if not flush_segment(
					ucd,
					compose_mode,
					limit,
					seg_scalars,
					seg_infos,
					out,
				) {
					return error(Error("limit exceeded", kind: "EOVERFLOW"))
				}
			}
			seg_scalars.append(scalar)
			seg_infos.append(rec.info)
			continue
		}

		var ui = 0

		while ui < units {
			var unit = ucd.uint16_le(63558 + (off + ui) * 2).get_or(0).to_int()

			if unit >= 0xD800 and unit < 0xDC00 {
				ui += 1

				low := ucd.uint16_le(63558 + (off + ui) * 2).get_or(0).to_int()
				unit = 0x10000 + (unit - 0xD800) * 1024 + (low - 0xDC00)
			}

			inf := if unit == scalar { rec.info } else { ucd_norm(ucd, unit).info }
			if (inf % 256) == 0 and not (compose_mode and (inf & 8192) != 0) {
				if not flush_segment(
					ucd,
					compose_mode,
					limit,
					seg_scalars,
					seg_infos,
					out,
				) {
					return error(Error("limit exceeded", kind: "EOVERFLOW"))
				}
			}
			seg_scalars.append(unit)
			seg_infos.append(inf)
			ui += 1
		}
	}

	if not flush_segment(ucd, compose_mode, limit, seg_scalars, seg_infos, out) {
		return error(Error("limit exceeded", kind: "EOVERFLOW"))
	}

	return ok(out.build().into_string() or "")
}
