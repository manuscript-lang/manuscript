import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",

	to_u8 from "@std/internal/c/int.ms",
	ascii_lower, ascii_upper from "@std/internal/text/ascii.ms",
)

// A position that is absent.
export NO_POS UInt := 18446744073709551615
// The ints of one group: name offset and length, first value index, value count.
GROUP_WIDTH UInt := 4
export CANON_UPPER List[UInt8] := [
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 33, 0, 35, 36, 37, 38, 39, 0, 0, 42, 43, 0, 45, 46, 0, 48, 49, 50,
	51, 52, 53, 54, 55, 56, 57, 0, 0, 0, 0, 0, 0, 0, 65, 66, 67, 68, 69, 70, 71, 72, 73,
	74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 0, 0, 0, 94, 95,
	96, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84,
	85, 86, 87, 88, 89, 90, 0, 124, 0, 126, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0
]
export CANON_LOWER List[UInt8] := [
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 33, 0, 35, 36, 37, 38, 39, 0, 0, 42, 43, 0, 45, 46, 0, 48, 49, 50,
	51, 52, 53, 54, 55, 56, 57, 0, 0, 0, 0, 0, 0, 0, 97, 98, 99, 100, 101, 102, 103,
	104, 105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120,
	121, 122, 0, 0, 0, 94, 95, 96, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107,
	108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 0, 124,
	0, 126, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
]

export fn header_token_byte(b Int) Bool {
	return b >= 0 and b < 256 and CANON_LOWER[b] != 0
}

export fn header_valid_name_range(hold b &Bytes, off, len UInt) Bool {
	if len == 0 or off + len > b.length() { return false }

	var i UInt = off
	end UInt := off + len

	while i < end {
		if CANON_LOWER[b[i].to_int()] == 0 { return false }

		i += 1
	}

	return true
}

export fn header_valid_name(hold b &Bytes) Bool {
	return header_valid_name_range(b, 0, b.length())
}

export fn header_valid_value_range(hold b &Bytes, off, len UInt) Bool {
	if len == 0 { return true }
	if off + len > b.length() { return false }

	var i UInt = off
	end UInt := off + len

	while i < end {
		c := b[i].to_int()
		if (c < 32 and c != 9) or c == 127 { return false }

		i += 1
	}

	return true
}

export fn header_eq_ci_range(hold a &Bytes, aoff, alen UInt, hold b &Bytes) Bool {
	blen UInt := b.length()
	if alen != blen or aoff + alen > a.length() { return false }

	var i UInt = 0

	while i < alen {
		ai := a[aoff + i].to_int()
		bi := b[i].to_int()
		ca := CANON_LOWER[ai].to_int()
		cb := CANON_LOWER[bi].to_int()
		if ca != cb or ca == 0 {
			if ascii_lower(ai) != ascii_lower(bi) { return false }
		}
		i += 1
	}

	return true
}

export fn header_eq_ci(hold a &Bytes, b &String) Bool {
	return header_eq_ci_range(a, 0, a.length(), b.view_bytes())
}

// Header values must be free of control bytes and valid UTF-8.
export fn header_valid_text(hold value &Bytes) Bool {
	return header_valid_value_range(value, 0, value.length()) and is_valid(value)
}

// Title-cases a token name (`content-type` -> `Content-Type`); other names pass
// through.
export fn header_canonical_name(name &Bytes) String {
	if not header_valid_name(name) { return name.decode_utf8() or "" }

	var out = BytesBuilder()
	out.reserve(name.length())
	header_append_canonical(out, name, 0, name.length())
	return out.build().decode_utf8() or ""
}

// The text with its ASCII letters lowercased. Lowercasing other scalars is not wanted:
// a name that changes length (the Kelvin sign becomes `k`) is returned as it is, and no
// header name matches it.
export fn header_ascii_lower_text(text &String) String {
	lowered := text.lower()
	if lowered.length() != text.length() { return text.clone() }

	return lowered
}

export fn header_append_canonical(
	var out &BytesBuilder, hold src &Bytes, off, len UInt
) Void {
	if len == 0 or off + len > src.length() { return }

	var upper = true
	var i UInt = off
	end UInt := off + len

	while i < end {
		bi := src[i].to_int()
		mapped := if upper { CANON_UPPER[bi] } else { CANON_LOWER[bi] }

		if mapped != 0 {
			out.append(mapped)
		} else {
			out.append(
				to_u8(
					if upper {
						ascii_upper(bi)
					} else {
						ascii_lower(bi)
					}
				)
			)
		}

		upper = bi == 45
		i += 1
	}
}

// Where a name is in the sorted groups, or where it belongs when absent.
export type GroupSearch {
	found Bool
	at UInt
}

// How many of a store's group and value slots are in use.
export type HeaderCounts {
	gc, vc UInt
}

// Binary search of the first `gc` groups, sorted by name, for `probe`; group names
// live in `src`. `canon` says the probe and every group name are already in canonical
// case; otherwise both compare as if they were.
export fn header_search(
	hold groups &List[UInt], gc UInt, hold src, probe &Bytes, canon Bool
) GroupSearch {
	var low UInt = 0
	var high = gc

	while low < high {
		mid := low + (high - low) / 2
		moff := groups[mid * GROUP_WIDTH]
		name := src.view(moff, moff + groups[mid * GROUP_WIDTH + 1])
		order := if canon { cmp_exact(probe, name) } else { cmp_canon(probe, name) }
		if order == 0 { return GroupSearch(found: true, at: mid) }

		if order > 0 { low = mid + 1 } else { high = mid }
	}

	return GroupSearch(found: false, at: low)
}

// Inserts at group index `at`, which has room, the group named `noff`/`nlen` whose one
// value is value `n.vc`.
export fn header_insert_group(
	var groups &List[UInt], n &HeaderCounts, at, noff, nlen UInt
) Void {
	var mg = n.gc

	while mg > at {
		for k in 0..GROUP_WIDTH {
			groups[mg * GROUP_WIDTH + k] = groups[(mg - 1) * GROUP_WIDTH + k]
		}
		mg -= 1
	}

	groups[at * GROUP_WIDTH] = noff
	groups[at * GROUP_WIDTH + 1] = nlen
	groups[at * GROUP_WIDTH + 2] = n.vc
	groups[at * GROUP_WIDTH + 3] = 1
}

// Removes group `g` of the `gc` groups; the caller drops its values.
export fn header_remove_group(var groups &List[UInt], gc, g UInt) Void {
	for j in g..gc - 1 {
		for k in 0..GROUP_WIDTH {
			groups[j * GROUP_WIDTH + k] = groups[(j + 1) * GROUP_WIDTH + k]
		}
	}
}

// Moves the values from index `at` up one slot, which the caller made room for, and the
// starts of the groups other than `g` with them.
export fn header_open_value(
	var groups, vals &List[UInt], n &HeaderCounts, g, at UInt
) Void {
	var mv = n.vc

	while mv > at {
		vals[mv * 2] = vals[(mv - 1) * 2]
		vals[mv * 2 + 1] = vals[(mv - 1) * 2 + 1]
		mv -= 1
	}

	for j in 0..n.gc {
		start := j * GROUP_WIDTH + 2
		if j != g and groups[start] >= at { groups[start] += 1 }
	}
}

// Removes `count` values from index `from`; the starts of the groups after them move
// down.
export fn header_drop_values(
	var groups, vals &List[UInt], n &HeaderCounts, from, count UInt
) Void {
	for mv in from..n.vc - count {
		vals[mv * 2] = vals[(mv + count) * 2]
		vals[mv * 2 + 1] = vals[(mv + count) * 2 + 1]
	}

	for k in 0..n.gc {
		start := k * GROUP_WIDTH + 2
		if groups[start] >= from + count { groups[start] -= count }
	}
}

fn cmp_len(alen, blen UInt) Int {
	if alen == blen { return 0 }
	return if alen < blen { -1 } else { 1 }
}

fn cmp_exact(hold a, b &Bytes) Int {
	n := if a.length() < b.length() { a.length() } else { b.length() }

	for i in 0..n {
		d := a[i].to_int() - b[i].to_int()
		if d != 0 { return d }
	}

	return cmp_len(a.length(), b.length())
}

// Compares as if both names were in canonical case ("content-type" equals
// "Content-Type").
fn cmp_canon(hold a, b &Bytes) Int {
	n := if a.length() < b.length() { a.length() } else { b.length() }
	var a_up = true
	var b_up = true

	for i in 0..n {
		ab := a[i].to_int()
		bb := b[i].to_int()
		ca := if a_up { CANON_UPPER[ab].to_int() } else { CANON_LOWER[ab].to_int() }
		cb := if b_up { CANON_UPPER[bb].to_int() } else { CANON_LOWER[bb].to_int() }
		if ca != cb { return ca - cb }

		a_up = ab == 45
		b_up = bb == 45
	}

	return cmp_len(a.length(), b.length())
}
