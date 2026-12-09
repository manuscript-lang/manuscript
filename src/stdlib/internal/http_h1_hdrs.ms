// The parsed request header store: names sorted in canonical order, each group
// owning the list of its values. Offsets point into one blob.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	CANON_LOWER, CANON_UPPER, header_eq_ci_range from "@std/internal/http_headers.ms",
)

// A missing group.
NO_POS UInt := 18446744073709551615

export type H1RawHdrs {
	blob BytesBuilder
	groups List[UInt]
	gc UInt
	vals List[UInt]
	vc UInt
}

// Where a name is in the sorted groups, or where it belongs when absent.
export type GroupSearch {
	found Bool
	at UInt
}

export fn h1_make_ints(cap UInt) List[UInt] {
	var out List[UInt] = []
	var i UInt = 0

	while i < cap {
		out.append(0)
		i += 1
	}

	return out
}

export fn h1_ensure_ints(var buf List[UInt], need UInt) Void {
	cur := buf.length()
	if cur >= need { return }

	var next = if cur > 0 { cur * 2 } else { 256 }
	while next < need {
		next *= 2
	}

	var i UInt = cur

	while i < next {
		buf.append(0)
		i += 1
	}
}

fn cmp_len(alen, blen UInt) Int {
	if alen == blen { return 0 }
	if alen < blen { return -1 }

	return 1
}

fn cmp_exact(hold a, b Bytes) Int {
	alen := a.length()
	blen := b.length()
	n := if alen < blen { alen } else { blen }
	var i UInt = 0

	while i < n {
		d := a[i].to_int() - b[i].to_int()
		if d != 0 { return d }

		i += 1
	}

	return cmp_len(alen, blen)
}

// Compares as if both names were in canonical case ("content-type" equals
// "Content-Type").
fn cmp_canon(hold a, b Bytes) Int {
	alen := a.length()
	blen := b.length()
	n := if alen < blen { alen } else { blen }
	var a_up = true
	var b_up = true
	var i UInt = 0

	while i < n {
		ab := a[i].to_int()
		bb := b[i].to_int()
		ca := if a_up { CANON_UPPER[ab].to_int() } else { CANON_LOWER[ab].to_int() }
		cb := if b_up { CANON_UPPER[bb].to_int() } else { CANON_LOWER[bb].to_int() }
		if ca != cb { return ca - cb }

		a_up = ab == 45
		b_up = bb == 45
		i += 1
	}

	return cmp_len(alen, blen)
}

// Searches the sorted groups for the name `probe`. Group names live in `src`. A hit
// returns the group index, a miss returns the insert point.
// `canon` says the probe and every group name are already in canonical case.
export fn h1_group_search(hold rh H1RawHdrs, hold src, probe Bytes, canon Bool) GroupSearch {
	var low UInt = 0
	var high UInt = rh.gc

	while low < high {
		mid := low + ((high - low) / 2)
		moff := rh.groups[mid * 4]
		mlen := rh.groups[(mid * 4) + 1]
		name := src.view(moff, moff + mlen)
		order := if canon { cmp_exact(probe, name) } else { cmp_canon(probe, name) }

		if order > 0 {
			low = mid + 1
		} else if order < 0 {
			high = mid
		} else {
			return GroupSearch(found: true, at: mid)
		}
	}

	return GroupSearch(found: false, at: low)
}

// The group index of a canonical-case header name, or `NO_POS`.
export fn find_raw_group_exact(hold rh H1RawHdrs, hold canon_name Bytes) UInt {
	bv := rh.blob.view(0, rh.blob.length())
	g := h1_group_search(rh, bv, canon_name, true)
	if not g.found { return NO_POS }

	return g.at
}

fn shift_groups_up(var rh H1RawHdrs, at UInt) Void {
	var mg = rh.gc

	while mg > at {
		var k UInt = 0

		while k < 4 {
			rh.groups[(mg * 4) + k] = rh.groups[((mg - 1) * 4) + k]
			k += 1
		}

		mg -= 1
	}
}

// Stores a value and returns its index.
export fn h1_push_value(var rh H1RawHdrs, voff, vlen UInt) UInt {
	h1_ensure_ints(rh.vals, (rh.vc + 1) * 2)
	rh.vals[rh.vc * 2] = voff
	rh.vals[(rh.vc * 2) + 1] = vlen
	rh.vc += 1
	return rh.vc - 1
}

// Adds a group named `noff`/`nlen` holding the value `vidx` at sorted position `at`.
export fn h1_group_insert(var rh H1RawHdrs, at, noff, nlen, vidx UInt) Void {
	h1_ensure_ints(rh.groups, (rh.gc + 1) * 4)
	shift_groups_up(rh, at)
	rh.groups[at * 4] = noff
	rh.groups[(at * 4) + 1] = nlen
	rh.groups[(at * 4) + 2] = vidx
	rh.groups[(at * 4) + 3] = 1
	rh.gc += 1
}

// Moves the values from index `at` up by one and the groups that start there with them.
fn open_value_slot(var rh H1RawHdrs, g, at UInt) Void {
	var mv = rh.vc

	while mv > at {
		rh.vals[mv * 2] = rh.vals[(mv - 1) * 2]
		rh.vals[(mv * 2) + 1] = rh.vals[((mv - 1) * 2) + 1]
		mv -= 1
	}

	var j UInt = 0

	while j < rh.gc {
		if j != g and rh.groups[(j * 4) + 2] >= at {
			rh.groups[(j * 4) + 2] = rh.groups[(j * 4) + 2] + 1
		}
		j += 1
	}
}

// Appends a value to group `g`, keeping its values contiguous.
export fn h1_group_add_value(var rh H1RawHdrs, g, voff, vlen UInt) Void {
	h1_ensure_ints(rh.vals, (rh.vc + 1) * 2)

	base := g * 4
	count := rh.groups[base + 3]
	at := rh.groups[base + 2] + count
	if at < rh.vc { open_value_slot(rh, g, at) }
	rh.vals[at * 2] = voff
	rh.vals[(at * 2) + 1] = vlen
	rh.vc += 1
	rh.groups[base + 3] = count + 1
}

// Removes `n` values starting at value index `from`; groups after them move up.
fn drop_values(var rh H1RawHdrs, from, n UInt) Void {
	var mv = from

	while mv + n < rh.vc {
		rh.vals[mv * 2] = rh.vals[(mv + n) * 2]
		rh.vals[(mv * 2) + 1] = rh.vals[((mv + n) * 2) + 1]
		mv += 1
	}

	rh.vc -= n

	var k UInt = 0

	while k < rh.gc {
		if rh.groups[(k * 4) + 2] >= from + n {
			rh.groups[(k * 4) + 2] = rh.groups[(k * 4) + 2] - n
		}
		k += 1
	}
}

export fn h1_raw_hdrs_remove(var rh H1RawHdrs, hold canon_name Bytes) Void {
	g := find_raw_group_exact(rh, canon_name)
	if g == NO_POS { return }

	vfirst := rh.groups[(g * 4) + 2]
	vcount := rh.groups[(g * 4) + 3]
	var j = g

	while j + 1 < rh.gc {
		var k UInt = 0

		while k < 4 {
			rh.groups[(j * 4) + k] = rh.groups[((j + 1) * 4) + k]
			k += 1
		}

		j += 1
	}

	rh.gc -= 1
	drop_values(rh, vfirst, vcount)
}

// Replaces every value of a header with `val`, adding the header when absent.
export fn h1_raw_hdrs_set(var rh H1RawHdrs, hold canon_name, val Bytes) Void {
	g := find_raw_group_exact(rh, canon_name)
	vlen := val.length()

	if g == NO_POS {
		noff := rh.blob.length()
		rh.blob.append_bytes(canon_name)

		voff := rh.blob.length()
		rh.blob.append_bytes(val)

		bv := rh.blob.view(0, rh.blob.length())
		at := h1_group_search(rh, bv, canon_name, true).at
		h1_group_insert(
			rh, at, noff, canon_name.length(), h1_push_value(rh, voff, vlen)
		)
		return
	}

	voff := rh.blob.length()
	rh.blob.append_bytes(val)

	base := g * 4
	vfirst := rh.groups[base + 2]
	vcount := rh.groups[base + 3]
	if vcount > 1 { drop_values(rh, vfirst + 1, vcount - 1) }
	rh.vals[vfirst * 2] = voff
	rh.vals[(vfirst * 2) + 1] = vlen
	rh.groups[base + 3] = 1
}

// Whether the comma or space separated list at `bv[off..off+len]` has `target` as a
// token, ignoring case.
export fn has_token_ci(hold bv Bytes, off, len UInt, target String) Bool {
	tb := target.view_bytes()
	var i UInt = 0

	while i < len {
		while i < len and is_separator(bv[off + i]) {
			i += 1
		}

		start := i
		while i < len and not is_separator(bv[off + i]) {
			i += 1
		}
		if i > start and header_eq_ci_range(bv, off + start, i - start, tb) {
			return true
		}
	}

	return false
}

fn is_separator(b UInt8) Bool {
	return b == 32 or b == 9 or b == 44
}
