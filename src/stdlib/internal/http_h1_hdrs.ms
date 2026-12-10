// The parsed request header store: names sorted in canonical order, each group
// owning the list of its values. Offsets point into one blob.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	HeaderCounts,
	NO_POS,
	header_drop_values,
	header_eq_ci_range,
	header_insert_group,
	header_open_value,
	header_remove_group,
	header_search from "@std/internal/http_headers.ms",
)

export type H1RawHdrs {
	blob BytesBuilder
	groups List[UInt]
	gc UInt
	vals List[UInt]
	vc UInt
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

export fn h1_ensure_ints(var buf &List[UInt], need UInt) Void {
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

// The group index of a canonical-case header name, or `NO_POS`.
export fn find_raw_group_exact(hold rh &H1RawHdrs, hold canon_name &Bytes) UInt {
	bv := rh.blob.view(0, rh.blob.length())
	g := header_search(rh.groups, rh.gc, bv, canon_name, true)
	if not g.found { return NO_POS }

	return g.at
}

// Stores a value and returns its index.
export fn h1_push_value(var rh &H1RawHdrs, voff, vlen UInt) UInt {
	h1_ensure_ints(rh.vals, (rh.vc + 1) * 2)
	rh.vals[rh.vc * 2] = voff
	rh.vals[(rh.vc * 2) + 1] = vlen
	rh.vc += 1
	return rh.vc - 1
}

// Adds a group named `noff`/`nlen` holding the value `vidx` at sorted position `at`.
export fn h1_group_insert(var rh &H1RawHdrs, at, noff, nlen, vidx UInt) Void {
	h1_ensure_ints(rh.groups, (rh.gc + 1) * 4)
	header_insert_group(rh.groups, HeaderCounts(gc: rh.gc, vc: vidx), at, noff, nlen)
	rh.gc += 1
}

// Appends a value to group `g`, keeping its values contiguous.
export fn h1_group_add_value(var rh &H1RawHdrs, g, voff, vlen UInt) Void {
	h1_ensure_ints(rh.vals, (rh.vc + 1) * 2)

	base := g * 4
	count := rh.groups[base + 3]
	at := rh.groups[base + 2] + count
	if at < rh.vc {
		header_open_value(rh.groups, rh.vals, HeaderCounts(gc: rh.gc, vc: rh.vc), g, at)
	}
	rh.vals[at * 2] = voff
	rh.vals[(at * 2) + 1] = vlen
	rh.vc += 1
	rh.groups[base + 3] = count + 1
}

export fn h1_raw_hdrs_remove(var rh &H1RawHdrs, hold canon_name &Bytes) Void {
	g := find_raw_group_exact(rh, canon_name)
	if g == NO_POS { return }

	vfirst := rh.groups[(g * 4) + 2]
	vcount := rh.groups[(g * 4) + 3]
	header_remove_group(rh.groups, rh.gc, g)
	rh.gc -= 1
	header_drop_values(
		rh.groups, rh.vals, HeaderCounts(gc: rh.gc, vc: rh.vc), vfirst, vcount
	)
	rh.vc -= vcount
}

// Replaces every value of a header with `val`, adding the header when absent.
export fn h1_raw_hdrs_set(var rh &H1RawHdrs, hold canon_name, val &Bytes) Void {
	g := find_raw_group_exact(rh, canon_name)
	vlen := val.length()

	if g == NO_POS {
		noff := rh.blob.length()
		rh.blob.append_bytes(canon_name)

		voff := rh.blob.length()
		rh.blob.append_bytes(val)

		bv := rh.blob.view(0, rh.blob.length())
		at := header_search(rh.groups, rh.gc, bv, canon_name, true).at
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

	if vcount > 1 {
		header_drop_values(
			rh.groups, rh.vals, HeaderCounts(gc: rh.gc, vc: rh.vc), vfirst + 1,
			vcount - 1
		)
		rh.vc -= vcount - 1
	}

	rh.vals[vfirst * 2] = voff
	rh.vals[(vfirst * 2) + 1] = vlen
	rh.groups[base + 3] = 1
}

// Whether the comma or space separated list at `bv[off..off+len]` has `target` as a
// token, ignoring case.
export fn has_token_ci(hold bv &Bytes, off, len UInt, target &String) Bool {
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
