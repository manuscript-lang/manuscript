import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",

	to_u8 from "@std/internal/c_int.ms",
	invalid_input from "@std/internal/errors.ms",
)

// A position that is absent.
export NO_POS UInt := 18446744073709551615
// The ints of one group: name offset and length, first value index, value count.
GROUP_WIDTH UInt := 4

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
	at := store.groups[g * 4 + 2] + store.groups[g * 4 + 3]
	vc := store.vals.length() / 2
	store.vals.append(0)
	store.vals.append(0)
	header_open_value(
		store.groups, store.vals, HeaderCounts(gc: store.groups.length() / 4, vc: vc),
		g, at
	)
	store.vals[at * 2] = voff
	store.vals[at * 2 + 1] = vlen
	store.groups[g * 4 + 3] = store.groups[g * 4 + 3] + 1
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

	vfirst := store.groups[g * 4 + 2]
	vcount := store.groups[g * 4 + 3]
	gc := store.groups.length() / 4
	vc := store.vals.length() / 2
	header_remove_group(store.groups, gc, g)
	store.groups.truncate((gc - 1) * 4)
	header_drop_values(
		store.groups, store.vals, HeaderCounts(gc: gc - 1, vc: vc), vfirst, vcount
	)
	store.vals.truncate((vc - vcount) * 2)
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

	if vcount > 1 {
		vc := store.vals.length() / 2
		header_drop_values(
			store.groups, store.vals,
			HeaderCounts(gc: store.groups.length() / 4, vc: vc), vfirst + 1, vcount - 1
		)
		store.vals.truncate((vc - vcount + 1) * 2)
		store.groups[base + 3] = 1
	}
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

	var gc UInt = 0
	var vc UInt = 0

	for i in 0..count {
		sbase := i * 4
		nlen := spans[sbase + 1]
		vlen := spans[sbase + 3]
		noff := store.blob.length()
		header_store_append_canonical(store.blob, raw, spans[sbase], nlen)

		voff := store.blob.length()
		if vlen > 0 {
			store.blob.append_bytes(raw.view(spans[sbase + 2], spans[sbase + 2] + vlen))
		}

		bv := store.blob.view(0, store.blob.length())
		found := header_search(store.groups, gc, bv, bv.view(noff, noff + nlen), true)
		var at = vc

		if found.found {
			g := found.at
			at = store.groups[g * 4 + 2] + store.groups[g * 4 + 3]
			header_open_value(
				store.groups, store.vals, HeaderCounts(gc: gc, vc: vc), g, at
			)
			store.groups[g * 4 + 3] = store.groups[g * 4 + 3] + 1
		} else {
			header_insert_group(
				store.groups, HeaderCounts(gc: gc, vc: vc), found.at, noff, nlen
			)
			gc += 1
		}

		store.vals[at * 2] = voff
		store.vals[at * 2 + 1] = vlen
		vc += 1
	}

	store.groups.truncate(gc * 4)
	store.vals.truncate(vc * 2)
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
	hold groups List[UInt], gc UInt, hold src, probe Bytes, canon Bool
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
	var groups List[UInt], n HeaderCounts, at, noff, nlen UInt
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
export fn header_remove_group(var groups List[UInt], gc, g UInt) Void {
	for j in g..gc - 1 {
		for k in 0..GROUP_WIDTH {
			groups[j * GROUP_WIDTH + k] = groups[(j + 1) * GROUP_WIDTH + k]
		}
	}
}

// Moves the values from index `at` up one slot, which the caller made room for, and the
// starts of the groups other than `g` with them.
export fn header_open_value(
	var groups, vals List[UInt], n HeaderCounts, g, at UInt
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
	var groups, vals List[UInt], n HeaderCounts, from, count UInt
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

fn cmp_exact(hold a, b Bytes) Int {
	n := if a.length() < b.length() { a.length() } else { b.length() }

	for i in 0..n {
		d := a[i].to_int() - b[i].to_int()
		if d != 0 { return d }
	}

	return cmp_len(a.length(), b.length())
}

// Compares as if both names were in canonical case ("content-type" equals
// "Content-Type").
fn cmp_canon(hold a, b Bytes) Int {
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
