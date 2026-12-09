import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",

	to_u8 from "@std/internal/c_int.ms",
	invalid_input from "@std/internal/errors.ms",
)

// A position that is absent.
NO_POS UInt := 18446744073709551615

// ms: clonable
export type HeaderStore {
	blob BytesBuilder
	groups List[UInt]
	vals List[UInt]
}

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

export fn header_ascii_lower(b Int) Int {
	if b >= 65 and b <= 90 { return b + 32 }
	return b
}

export fn header_ascii_upper(b Int) Int {
	if b >= 97 and b <= 122 { return b - 32 }
	return b
}

export fn header_valid_name_range(hold b Bytes, off, len UInt) Bool {
	if len == 0 or off + len > b.length() { return false }

	var i UInt = off
	end UInt := off + len

	while i < end {
		if CANON_LOWER[b[i].to_int()] == 0 { return false }

		i += 1
	}

	return true
}

export fn header_valid_name(hold b Bytes) Bool {
	return header_valid_name_range(b, 0, b.length())
}

export fn header_valid_value_range(hold b Bytes, off, len UInt) Bool {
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

export fn header_eq_ci_range(hold a Bytes, aoff, alen UInt, hold b Bytes) Bool {
	blen UInt := b.length()
	if alen != blen or aoff + alen > a.length() { return false }

	var i UInt = 0

	while i < alen {
		ai := a[aoff + i].to_int()
		bi := b[i].to_int()
		ca := CANON_LOWER[ai].to_int()
		cb := CANON_LOWER[bi].to_int()
		if ca != cb or ca == 0 {
			if header_ascii_lower(ai) != header_ascii_lower(bi) { return false }
		}
		i += 1
	}

	return true
}

export fn header_eq_ci(hold a Bytes, b String) Bool {
	return header_eq_ci_range(a, 0, a.length(), b.view_bytes())
}

// Header values must be free of control bytes and valid UTF-8.
export fn header_valid_text(hold value Bytes) Bool {
	return header_valid_value_range(value, 0, value.length()) and is_valid(value)
}

// Title-cases a token name (`content-type` -> `Content-Type`); other names pass
// through.
export fn header_canonical_name(name Bytes) String {
	if not header_valid_name(name) { return name.decode_utf8() or "" }

	var out = BytesBuilder()
	out.reserve(name.length())
	header_store_append_canonical(out, name, 0, name.length())
	return out.build().decode_utf8() or ""
}

export fn header_ascii_lower_text(text String) String {
	raw := text.view_bytes()
	var out = BytesBuilder()
	out.reserve(raw.length())
	for b in raw.values() {
		out.append(to_u8(header_ascii_lower(b.to_int())))
	}
	return out.build().decode_utf8() or ""
}

export fn header_store_append_canonical(
	var out BytesBuilder, hold src Bytes, off, len UInt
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
			out.append(to_u8(
				if upper {
					header_ascii_upper(bi)
				} else {
					header_ascii_lower(bi)
				}
			))
		}

		upper = bi == 45
		i += 1
	}
}

// Whether `n` bytes at both `aoff` and `boff` lie inside `blob`.
fn spans_inside(hold blob Bytes, aoff, boff, n UInt) Bool {
	if n == 0 { return false }
	return aoff + n <= blob.length() and boff + n <= blob.length()
}

fn span_cmp(hold blob Bytes, aoff, alen, boff, blen UInt) Int {
	n UInt := if alen < blen { alen } else { blen }

	if spans_inside(blob, aoff, boff, n) {
		var i UInt = 0

		while i < n {
			ab := blob[aoff + i].to_int()
			bb := blob[boff + i].to_int()
			if ab != bb { return ab - bb }

			i += 1
		}
	}

	if alen == blen { return 0 }
	if alen < blen { return -1 }

	return 1
}

export fn header_store_new() HeaderStore {
	return HeaderStore(blob: BytesBuilder(), groups: [], vals: [])
}

export fn header_store_reset(var store HeaderStore) Void {
	store.blob.clear()
	store.groups.clear()
	store.vals.clear()
}

export fn header_store_clone(hold store HeaderStore) HeaderStore {
	var blob = BytesBuilder()
	blen UInt := store.blob.length()

	if blen > 0 {
		blob.reserve(blen)
		blob.append_bytes(store.blob.view(0, blen))
	}

	return HeaderStore(
		blob: blob, groups: store.groups.clone(), vals: store.vals.clone()
	)
}

export fn header_store_find_group(hold store HeaderStore, hold name Bytes) UInt {
	gcount UInt := store.groups.length() / 4
	nlen UInt := name.length()
	if gcount == 0 { return NO_POS }

	blen UInt := store.blob.length()
	bv := store.blob.view(0, blen)
	var g UInt = 0

	while g < gcount {
		base UInt := g * 4
		noff UInt := store.groups[base]
		glen UInt := store.groups[base + 1]
		if glen == nlen and header_eq_ci_range(bv, noff, glen, name) { return g }

		g += 1
	}

	return NO_POS
}

fn append_val_pair(var store HeaderStore, g, voff, vlen UInt) Void {
	base UInt := g * 4
	vfirst UInt := store.groups[base + 2]
	vcount UInt := store.groups[base + 3]
	at UInt := vfirst + vcount
	old_vcount UInt := store.vals.length() / 2
	store.vals.append(0)
	store.vals.append(0)

	var mv UInt = old_vcount

	while mv > at {
		store.vals[mv * 2] = store.vals[(mv - 1) * 2]
		store.vals[(mv * 2) + 1] = store.vals[((mv - 1) * 2) + 1]
		mv -= 1
	}

	store.vals[at * 2] = voff
	store.vals[(at * 2) + 1] = vlen

	gcount UInt := store.groups.length() / 4
	var j UInt = 0

	while j < gcount {
		if j != g and store.groups[(j * 4) + 2] >= at {
			store.groups[(j * 4) + 2] = store.groups[(j * 4) + 2] + 1
		}
		j += 1
	}

	store.groups[base + 3] = vcount + 1
}

fn add_raw(var store HeaderStore, hold name, value Bytes) Void {
	g UInt := header_store_find_group(store, name)

	if g != NO_POS {
		voff UInt := store.blob.length()
		store.blob.append_bytes(value)
		append_val_pair(store, g, voff, value.length())
		return
	}

	noff UInt := store.blob.length()
	store.blob.append_bytes(name)

	voff UInt := store.blob.length()
	store.blob.append_bytes(value)

	vf UInt := store.vals.length() / 2
	store.vals.append(voff)
	store.vals.append(value.length())
	store.groups.append(noff)
	store.groups.append(name.length())
	store.groups.append(vf)
	store.groups.append(1)
}

export fn header_store_append(var store HeaderStore, name String, value Bytes) Void! {
	nb := name.view_bytes()
	if not header_valid_name(nb) {
		return error(invalid_input())
	}

	add_raw(store, nb, value)
}

export fn header_store_remove(var store HeaderStore, name String) Bool {
	nb := name.view_bytes()
	g UInt := header_store_find_group(store, nb)
	if g == NO_POS { return false }

	base UInt := g * 4
	vfirst UInt := store.groups[base + 2]
	vcount UInt := store.groups[base + 3]
	gcount UInt := store.groups.length() / 4
	rem_g UInt := gcount - 1
	var j UInt = g

	while j < rem_g {
		db UInt := j * 4
		sb UInt := (j + 1) * 4
		store.groups[db] = store.groups[sb]
		store.groups[db + 1] = store.groups[sb + 1]
		store.groups[db + 2] = store.groups[sb + 2]
		store.groups[db + 3] = store.groups[sb + 3]
		j += 1
	}

	store.groups.truncate(rem_g * 4)

	if vcount > 0 {
		old_vcount UInt := store.vals.length() / 2
		tail := vfirst + vcount
		rem_v UInt := old_vcount - vcount
		var mv UInt = vfirst

		while mv < rem_v {
			store.vals[mv * 2] = store.vals[(mv + vcount) * 2]
			store.vals[(mv * 2) + 1] = store.vals[((mv + vcount) * 2) + 1]
			mv += 1
		}

		store.vals.truncate(rem_v * 2)

		var k UInt = 0

		while k < rem_g {
			if store.groups[(k * 4) + 2] >= tail {
				store.groups[(k * 4) + 2] = store.groups[(k * 4) + 2] - vcount
			}
			k += 1
		}
	}

	return true
}

export fn header_store_set(var store HeaderStore, name, value String) Void {
	nb := name.view_bytes()
	vb := value.view_bytes()
	g UInt := header_store_find_group(store, nb)

	if g == NO_POS {
		add_raw(store, nb, vb)
		return
	}

	base UInt := g * 4
	vfirst UInt := store.groups[base + 2]
	vcount UInt := store.groups[base + 3]
	voff UInt := store.blob.length()
	store.blob.append_bytes(vb)
	store.vals[vfirst * 2] = voff
	store.vals[(vfirst * 2) + 1] = vb.length()

	extra UInt := vcount - 1

	if extra > 0 {
		old_vcount UInt := store.vals.length() / 2
		tail := vfirst + vcount
		rem_v UInt := old_vcount - extra
		var mv UInt = vfirst + 1

		while mv < rem_v {
			store.vals[mv * 2] = store.vals[(mv + extra) * 2]
			store.vals[(mv * 2) + 1] = store.vals[((mv + extra) * 2) + 1]
			mv += 1
		}

		store.vals.truncate(rem_v * 2)

		gcount UInt := store.groups.length() / 4
		var k UInt = 0

		while k < gcount {
			if store.groups[(k * 4) + 2] >= tail {
				store.groups[(k * 4) + 2] = store.groups[(k * 4) + 2] - extra
			}
			k += 1
		}
	}

	store.groups[base + 3] = 1
}

export fn header_store_contains(hold store HeaderStore, name String) Bool {
	return header_store_find_group(store, name.view_bytes()) != NO_POS
}

export fn header_store_first_utf8(hold store HeaderStore, name String) String? {
	g UInt := header_store_find_group(store, name.view_bytes())
	if g == NO_POS { return null }

	base UInt := g * 4
	vfirst UInt := store.groups[base + 2]
	vcount UInt := store.groups[base + 3]
	bv := store.blob.view(0, store.blob.length())
	var i UInt = 0

	while i < vcount {
		vi UInt := (vfirst + i) * 2
		voff UInt := store.vals[vi]
		vlen UInt := store.vals[vi + 1]
		text := bv.decode_utf8_range(voff, voff + vlen)
		if text != null { return text }

		i += 1
	}

	return null
}

export fn header_store_values(hold store HeaderStore, name String) List[Bytes]? {
	g UInt := header_store_find_group(store, name.view_bytes())
	if g == NO_POS { return null }

	base UInt := g * 4
	vfirst UInt := store.groups[base + 2]
	vcount UInt := store.groups[base + 3]
	bv := store.blob.view(0, store.blob.length())
	var out List[Bytes] = []
	var i UInt = 0

	while i < vcount {
		vi UInt := (vfirst + i) * 2
		voff UInt := store.vals[vi]
		vlen UInt := store.vals[vi + 1]
		out.append(bv.view(voff, voff + vlen).clone())
		i += 1
	}

	return out
}

export fn header_store_names(hold store HeaderStore) List[String] {
	gcount UInt := store.groups.length() / 4
	var out List[String] = []
	if gcount == 0 { return out }

	bv := store.blob.view(0, store.blob.length())
	var g UInt = 0

	while g < gcount {
		base UInt := g * 4
		noff UInt := store.groups[base]
		nlen UInt := store.groups[base + 1]
		out.append(bv.decode_utf8_range(noff, noff + nlen) or "")
		g += 1
	}

	return out
}

// Appends `n` zeros to `list`, which a reset store keeps the capacity of.
fn append_zeros(var list List[UInt], n UInt) Void {
	for i in 0..n {
		list.append(0)
	}
}

// One header as it was appended to the blob: where its canonical name and its value
// start, and their lengths.
type StoredHeader {
	noff, nlen, voff, vlen UInt
}

// How many groups and values the store holds so far, while it fills.
type StoreFill {
	gc, vc UInt
}

// The result of searching the groups: the index of the group with the name, or `NO_POS`
// when there is none, and the index `low` where such a group belongs.
type GroupSearch {
	hit, low UInt
}

// Binary search of the first `gc` groups, which are sorted by name, for `name`.
fn find_group(hold store HeaderStore, item StoredHeader, gc UInt) GroupSearch {
	var low UInt = 0
	var high = gc
	if gc == 0 { return GroupSearch(NO_POS, 0) }

	bv := store.blob.view(0, store.blob.length())

	while low < high {
		mid := low + ((high - low) / 2)
		mbase := mid * 4
		order := span_cmp(
			bv, item.noff, item.nlen, store.groups[mbase], store.groups[mbase + 1]
		)
		if order == 0 { return GroupSearch(mid, low) }

		if order > 0 { low = mid + 1 } else { high = mid }
	}

	return GroupSearch(NO_POS, low)
}

// Adds the value of `item` to the existing group `hit`, shifting later values and the
// groups that point past them.
fn add_to_group(
	var store HeaderStore, var fill StoreFill, hit UInt, item StoredHeader
) Void {
	hbase := hit * 4
	vcnt := store.groups[hbase + 3]
	at := store.groups[hbase + 2] + vcnt

	if at < fill.vc {
		var mv UInt = fill.vc

		while mv > at {
			store.vals[mv * 2] = store.vals[(mv - 1) * 2]
			store.vals[(mv * 2) + 1] = store.vals[((mv - 1) * 2) + 1]
			mv -= 1
		}

		for j in 0..fill.gc {
			if j != hit and store.groups[(j * 4) + 2] >= at {
				store.groups[(j * 4) + 2] = store.groups[(j * 4) + 2] + 1
			}
		}
	}

	store.vals[at * 2] = item.voff
	store.vals[(at * 2) + 1] = item.vlen
	fill.vc += 1
	store.groups[hbase + 3] = vcnt + 1
}

// Inserts a new group for `item` at index `low`, shifting later groups up.
fn add_group(
	var store HeaderStore, var fill StoreFill, low UInt, item StoredHeader
) Void {
	var mg UInt = fill.gc

	while mg > low {
		db := mg * 4
		sb := (mg - 1) * 4
		store.groups[db] = store.groups[sb]
		store.groups[db + 1] = store.groups[sb + 1]
		store.groups[db + 2] = store.groups[sb + 2]
		store.groups[db + 3] = store.groups[sb + 3]
		mg -= 1
	}

	store.vals[fill.vc * 2] = item.voff
	store.vals[(fill.vc * 2) + 1] = item.vlen

	gb := low * 4
	store.groups[gb] = item.noff
	store.groups[gb + 1] = item.nlen
	store.groups[gb + 2] = fill.vc
	store.groups[gb + 3] = 1
	fill.vc += 1
	fill.gc += 1
}

export fn header_store_from_spans(
	hold raw Bytes, spans List[UInt], count UInt, var store HeaderStore
) Void {
	header_store_reset(store)
	if count == 0 { return }

	var total UInt = 0
	for i in 0..count {
		total += spans[i * 4 + 1] + spans[i * 4 + 3]
	}
	store.blob.reserve(total)
	append_zeros(store.groups, count * 4)
	append_zeros(store.vals, count * 2)

	var fill = StoreFill(gc: 0, vc: 0)

	for i in 0..count {
		sbase := i * 4
		nlen := spans[sbase + 1]
		vlen := spans[sbase + 3]
		noff := store.blob.length()
		header_store_append_canonical(store.blob, raw, spans[sbase], nlen)

		found := find_group(store, StoredHeader(noff, nlen, 0, 0), fill.gc)
		hit := found.hit
		low := found.low
		voff := store.blob.length()
		if vlen > 0 {
			store.blob.append_bytes(raw.view(spans[sbase + 2], spans[sbase + 2] + vlen))
		}

		item := StoredHeader(noff, nlen, voff, vlen)

		if hit != NO_POS {
			add_to_group(store, fill, hit, item)
		} else {
			add_group(store, fill, low, item)
		}
	}

	store.groups.truncate(fill.gc * 4)
	store.vals.truncate(fill.vc * 2)
}

export fn header_store_is_text(hold store HeaderStore) Bool {
	blen UInt := store.blob.length()
	if blen == 0 { return true }

	bv := store.blob.view(0, blen)
	nbytes UInt := bv.length()
	var i UInt = 0
	var ascii = true

	while i < nbytes {
		if bv[i].to_int() >= 128 {
			ascii = false
			break
		}

		i += 1
	}

	if ascii { return true }

	vc UInt := store.vals.length() / 2
	var v UInt = 0

	while v < vc {
		vi UInt := v * 2
		voff UInt := store.vals[vi]
		vlen UInt := store.vals[vi + 1]
		if vlen > 0 {
			if bv.decode_utf8_range(voff, voff + vlen) == null { return false }
		}
		v += 1
	}

	return true
}
