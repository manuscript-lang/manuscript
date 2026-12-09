import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Error from "@std/core.ms",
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
	for i in 0..raw.length() {
		out.append(to_u8(header_ascii_lower(raw[i].to_int())))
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

fn span_cmp(hold blob Bytes, aoff, alen, boff, blen UInt) Int {
	n UInt := if alen < blen { alen } else { blen }
	total UInt := blob.length()

	if n > 0 and aoff + n <= total and boff + n <= total {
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

export fn header_store_from_spans(
	hold raw Bytes, spans List[UInt], count UInt, var store HeaderStore
) Void {
	header_store_reset(store)
	if count == 0 { return }

	var total UInt = 0
	var i UInt = 0

	while i < count {
		sbase := i * 4
		total += spans[sbase + 1] + spans[sbase + 3]
		i += 1
	}

	store.blob.reserve(total)

	var gc UInt = 0
	var vc UInt = 0
	var gidx UInt = 0

	while gidx < count * 4 {
		store.groups.append(0)
		gidx += 1
	}

	var vidx UInt = 0

	while vidx < count * 2 {
		store.vals.append(0)
		vidx += 1
	}

	i = 0

	while i < count {
		sbase := i * 4
		noff_raw := spans[sbase]
		nlen UInt := spans[sbase + 1]
		voff_raw UInt := spans[sbase + 2]
		vlen UInt := spans[sbase + 3]
		noff UInt := store.blob.length()
		header_store_append_canonical(store.blob, raw, noff_raw, nlen)

		var low UInt = 0
		var high UInt = gc
		var hit UInt = NO_POS

		if gc > 0 {
			bv := store.blob.view(0, store.blob.length())

			while low < high {
				mid UInt := low + ((high - low) / 2)
				mbase := mid * 4
				moff UInt := store.groups[mbase]
				mlen UInt := store.groups[mbase + 1]
				order := span_cmp(bv, noff, nlen, moff, mlen)

				if order > 0 {
					low = mid + 1
				} else if order < 0 {
					high = mid
				} else {
					hit = mid
					break
				}
			}
		}

		voff UInt := store.blob.length()
		if vlen > 0 {
			store.blob.append_bytes(raw.view(voff_raw, voff_raw + vlen))
		}

		if hit != NO_POS {
			hbase UInt := hit * 4
			vfirst UInt := store.groups[hbase + 2]
			vcnt UInt := store.groups[hbase + 3]
			at UInt := vfirst + vcnt

			if at < vc {
				var mv UInt = vc

				while mv > at {
					store.vals[mv * 2] = store.vals[(mv - 1) * 2]
					store.vals[(mv * 2) + 1] = store.vals[((mv - 1) * 2) + 1]
					mv -= 1
				}

				var j UInt = 0

				while j < gc {
					if j != hit and store.groups[(j * 4) + 2] >= at {
						store.groups[(j * 4) + 2] = store.groups[(j * 4) + 2] + 1
					}
					j += 1
				}
			}

			store.vals[at * 2] = voff
			store.vals[(at * 2) + 1] = vlen
			vc += 1
			store.groups[hbase + 3] = vcnt + 1
		} else {
			if low < gc {
				var mg UInt = gc

				while mg > low {
					db UInt := mg * 4
					sb UInt := (mg - 1) * 4
					store.groups[db] = store.groups[sb]
					store.groups[db + 1] = store.groups[sb + 1]
					store.groups[db + 2] = store.groups[sb + 2]
					store.groups[db + 3] = store.groups[sb + 3]
					mg -= 1
				}
			}

			store.vals[vc * 2] = voff
			store.vals[(vc * 2) + 1] = vlen

			gb UInt := low * 4
			store.groups[gb] = noff
			store.groups[gb + 1] = nlen
			store.groups[gb + 2] = vc
			store.groups[gb + 3] = 1
			vc += 1
			gc += 1
		}

		i += 1
	}

	store.groups.truncate(gc * 4)
	store.vals.truncate(vc * 2)
}

export fn header_store_is_text(hold store HeaderStore) Bool {
	blen UInt := store.blob.length()
	if blen == 0 { return true }

	bv := store.blob.view(0, blen)
	vlen UInt := bv.length()
	var i UInt = 0
	var ascii = true

	while i < vlen {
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
