// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CChar,
	CFn,
	CInt,
	CSize,
	ConstPtr,
	Ptr,
	c_fn,
	c_str,
	const_pointer_to,
	list_ptr,
	pointer_to from "@std/c.ms",
	base64_decode from "@std/data/encoding.ms",
)

MS_STATUS_OK := 0
MS_STATUS_INVALID_INPUT := 1
MS_STATUS_LIMIT_EXCEEDED := 3
MS_STATUS_INVALID_DATA := 4
MS_STATUS_FAILED := 11
JSON_DEPTH_CEILING := 100000
MAX_DECODE_DEPTH := 2048
STRING_MAX_LENGTH := 2147483647
I64_MAX := 9223372036854775807
KIND_NULL := 0
KIND_BOOL := 1
KIND_NUMBER := 2
KIND_STRING := 3
KIND_ARRAY := 4
KIND_OBJECT := 5
WHY_TYPE := 0
WHY_KIND := 1
WHY_MISSING := 2
WHY_UNKNOWN := 3
WHY_VARIANT := 4
SH_VOID := 0
SH_BOOL := 1
SH_INT := 2
SH_UINT := 3
SH_FLOAT := 4
SH_STRING := 5
SH_BYTES := 6
SH_LIST := 7
SH_MAP := 8
SH_SET := 9
SH_OPTIONAL := 10
SH_RECORD := 11
SH_ALTERNATIVE := 12
SH_BIGINT := 13
SH_DECIMAL := 14
SH_OBJECT := 17
SH_FLAG_BOXED := 1
SH_FLAG_NULLABLE := 2
SH_FLAG_BYTE_TAG := 2
SH_FLAG_JSON_TREE := 16
SH_FLAG_HEAP_PAYLOAD := 32
SH_MEMBER_DEFAULT := 1
HEX_UPPER := "0123456789ABCDEF"

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern fn memset(dst Ptr[Void], c CInt, n CSize) Ptr[Void]?

extern fn ms_alloc_zeroed(size CSize) Ptr[Void]

extern fn ms_free(ptr Ptr[Void]) Void

extern fn strtod(s ConstPtr[CChar], end Ptr[Void]?) Float

extern fn strtof(s ConstPtr[CChar], end Ptr[Void]?) Float32

extern fn msstd_bigint_parse_dec(s String, out Ptr[Ptr[Void]?]) UInt8

extern fn msstd_decimal_parse(s String, out Ptr[Void]) UInt8

extern fn msstd_sh_add(base ConstPtr[Void], off Int) Ptr[Void]

extern fn msstd_sh_set_str(dst Ptr[Void], s String) Void

extern fn msstd_sh_set_bytes(dst Ptr[Void], b Bytes) Void

extern fn msstd_json_read_ready() CInt

extern fn msstd_json_read_register(
	tree_cb CFn[
		fn(
			ConstPtr[Void],
			UInt8,
			Int64,
			UInt8,
			Int64,
			UInt8,
			Int64,
			ConstPtr[Void],
			ConstPtr[Void],
			Ptr[Void],
			Ptr[Void]?,
		) UInt8
	],
	decode_cb CFn[
		fn(
			ConstPtr[Void],
			ConstPtr[Void],
			UInt8,
			Int64,
			UInt8,
			Int64,
			UInt8,
			Int64,
			UInt8,
			Ptr[Void],
			Ptr[Void]?,
		) UInt8
	],
) Void

extern fn msstd_sh_read_str(value ConstPtr[Void]) String

extern fn msstd_jr_parse_object(
	table ConstPtr[Void],
	idx Int,
	is_str CInt,
	s String,
	slot Ptr[Void],
) CInt

extern fn msstd_jr_run_default(
	table ConstPtr[Void],
	mem_idx Int,
	slot Ptr[Void],
	base ConstPtr[Void],
) CInt

extern fn msstd_jr_drop_slot(table ConstPtr[Void], idx Int, slot Ptr[Void]) Void

extern fn msstd_jr_list_op(
	op CInt,
	slot Ptr[Void],
	table ConstPtr[Void],
	elem_idx,
	count Int,
	elem_size_out Ptr[Int],
) Void

extern fn msstd_jr_map_op(
	op CInt,
	slot Ptr[Void],
	table ConstPtr[Void],
	k_idx,
	v_idx,
	count Int,
	a,
	b Ptr[Void]?,
) CInt

extern fn msstd_jr_ctor_prim(
	ctor ConstPtr[Void],
	kind Int,
	b UInt8,
	s String,
	out Ptr[Void],
) Void

extern fn msstd_jr_tree_arr_op(
	op CInt,
	list_slot Ptr[Void]?,
	arg ConstPtr[Void]?,
	a,
	b Int,
	out Ptr[Void]?,
) Ptr[Void]?

extern fn msstd_jr_tree_map_op(
	op CInt,
	map_slot Ptr[Void]?,
	desc ConstPtr[Void],
	key String,
	count Int,
	arg Ptr[Void]?,
) Ptr[Void]?

fn sh_u32(p ConstPtr[Void], off Int) Int {
	q ConstPtr[UInt32] := msstd_sh_add(p, off).as_const()
	return q.read().to_int()
}

fn sh_opt_cptr(p ConstPtr[Void], off Int) ConstPtr[Void]? {
	q ConstPtr[ConstPtr[Void]?] := msstd_sh_add(p, off).as_const()
	return q.read()
}

fn sh_img(table ConstPtr[Void]) ConstPtr[Void] {
	p ConstPtr[ConstPtr[Void]?] := table
	return p.read() or table
}

fn sh_root(table ConstPtr[Void]) Int {
	return sh_u32(sh_img(table), 28)
}

fn sh_shape(table ConstPtr[Void], idx Int, var out List[UInt32]) Void {
	img := sh_img(table)
	sp := msstd_sh_add(img, sh_u32(img, 4) + idx * 32).as_const()
	void memcpy(list_ptr(out), sp, 32)
}

fn sh_member(table ConstPtr[Void], idx Int, var out List[UInt32]) Void {
	img := sh_img(table)
	mp := msstd_sh_add(img, sh_u32(img, 12) + idx * 32).as_const()
	void memcpy(list_ptr(out), mp, 32)
}

fn sh_str_at(table ConstPtr[Void], name_off Int) String {
	if name_off == 4294967295 or name_off < 0 { return "" }

	img := sh_img(table)
	cstr ConstPtr[CChar] := msstd_sh_add(img, sh_u32(img, 20) + name_off).as_const()
	return cstr.decode_utf8() or ""
}

fn jr_alloc(size Int) Ptr[Void] {
	n := if size > 0 { size } else { 1 }
	return ms_alloc_zeroed(n.to_uint64() or 1)
}

fn jr_zero(ptr Ptr[Void], size Int) Void {
	if size > 0 { void memset(ptr, 0, size.to_uint64() or 0) }
}

fn jr_write_ptr(slot, p Ptr[Void]) Void {
	var x Ptr[Void]? = p
	void memcpy(slot, const_pointer_to(x), 8)
}

fn jr_write_u8(slot Ptr[Void], v UInt8) Void {
	var x = v
	void memcpy(slot, const_pointer_to(x), 1)
}

fn jr_write_i64(slot Ptr[Void], v Int) Void {
	var x = v
	void memcpy(slot, const_pointer_to(x), 8)
}

fn jr_write_u64(slot Ptr[Void], v UInt64) Void {
	var x = v
	void memcpy(slot, const_pointer_to(x), 8)
}

fn jr_write_int(slot Ptr[Void], sz, v Int) Void {
	if sz == 1 {
		var n = (v & 255).to_uint8() or 0
		void memcpy(slot, const_pointer_to(n), 1)
	} else if sz == 2 {
		var n = (v & 65535).to_uint16() or 0
		void memcpy(slot, const_pointer_to(n), 2)
	} else if sz == 4 {
		var n = (v & 4294967295).to_uint32() or 0
		void memcpy(slot, const_pointer_to(n), 4)
	} else {
		jr_write_i64(slot, v)
	}
}

fn jr_write_alt_tag(base Ptr[Void], flags, extra Int, tag UInt32) Void {
	dst := msstd_sh_add(base.as_const(), extra)

	if (flags & SH_FLAG_BYTE_TAG) != 0 {
		jr_write_u8(dst, (tag.to_int() & 255).to_uint8() or 0)
	} else {
		jr_write_i64(dst, tag.to_int())
	}
}

fn jr_desc_size(desc ConstPtr[Void]) Int {
	p ConstPtr[UInt32] := desc
	return p.read().to_int()
}

fn jr_desc_valid(desc ConstPtr[Void]) Bool {
	sz := jr_desc_size(desc)
	p ConstPtr[UInt32] := msstd_sh_add(desc, 4).as_const()
	al := p.read().to_int()
	return al <= 8 and sz > 0 and (sz % 8) == 0
}

fn jr_ptr_field(slot Ptr[Void], elem_size, index Int) Ptr[Void] {
	p Ptr[Ptr[Void]?] := slot
	base := p.read() or slot
	return msstd_sh_add(base.as_const(), index * elem_size)
}

fn jr_list_set_len(slot Ptr[Void], n Int) Void {
	jr_write_i64(msstd_sh_add(slot.as_const(), 8), n)
}

type LimitsResult {
	status, max_depth, max_values Int
}

type JsonNode {
	kind, first, count Int
	text String
}

type JsonMember {
	key String
	val Int
}

type JsonFrame {
	arr Bool
	start Int
}

type JsonDoc {
	nodes List[JsonNode]
	items List[Int]
	members List[JsonMember]
	pending List[Int]
	open_m List[JsonMember]
	frames List[JsonFrame]
	root Int
	has_err Bool
	err_node, err_code Int
	err_text String
}

type Scanner {
	n, pos, count, max_depth, max_values Int
	limit_hit, duplicate Bool
	open List[Int]
}

type StrRead {
	ok Bool
	value String
}

type U64Res {
	ok, neg Bool
	mag UInt64
}

type I64Res {
	ok Bool
	val Int
}

type TreeFrame {
	node_id Int
	is_arr Bool
	container Ptr[Void]
	count, idx Int
	target Ptr[Void]
	item_slot Ptr[Void]?
}

type DfsFrame {
	nd, next Int
}

fn check_limits(
	len Int,
	has_b UInt8,
	max_b Int64,
	has_d UInt8,
	max_d Int64,
	has_v UInt8,
	max_v Int64,
) LimitsResult {
	mb := max_b.to_int()
	md := max_d.to_int()
	mv := max_v.to_int()
	if ((has_b != 0 and mb < 0) or (has_d != 0 and md < 0) or (has_v != 0 and mv < 0)) {
		return LimitsResult(
			status: MS_STATUS_INVALID_INPUT,
			max_depth: 0,
			max_values: 0,
		)
	}
	if len > STRING_MAX_LENGTH or (has_b != 0 and len > mb) {
		return LimitsResult(
			status: MS_STATUS_LIMIT_EXCEEDED,
			max_depth: 0,
			max_values: 0,
		)
	}

	lim_d := if has_d != 0 and md < JSON_DEPTH_CEILING {
		md
	} else {
		JSON_DEPTH_CEILING
	}
	lim_v := if has_v != 0 { mv } else { I64_MAX }
	return LimitsResult(status: MS_STATUS_OK, max_depth: lim_d, max_values: lim_v)
}

fn hex_val(b Int) Int {
	if b >= 48 and b <= 57 { return b - 48 }
	if b >= 97 and b <= 102 { return b - 87 }
	if b >= 65 and b <= 70 { return b - 55 }

	return -1
}

fn parse_hex4(raw Bytes, n, at Int) Int {
	if at > n - 4 { return -1 }

	var v = 0
	var i = at

	while i < at + 4 {
		d := hex_val(raw.get(i).to_int())
		if d < 0 { return -1 }

		v = (v << 4) | d
		i += 1
	}

	return v
}

fn decode_u_pair(raw Bytes, n, u_pos Int, var out_cp List[Int]) Int {
	var pos = u_pos
	u := parse_hex4(raw, n, pos + 1)
	if u < 0 or (u >= 0xDC00 and u <= 0xDFFF) { return -1 }

	pos += 4

	var cp = u

	if u >= 0xD800 and u <= 0xDBFF {
		if (
			pos + 2 >= n
			or raw.get(pos + 1).to_int() != 92
			or raw.get(pos + 2).to_int() != 117
		) { return -1 }

		lo := parse_hex4(raw, n, pos + 3)
		if lo < 0xDC00 or lo > 0xDFFF { return -1 }

		cp = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00)
		pos += 6
	}

	out_cp[0] = cp
	return pos
}

fn unicode_valid(raw Bytes, n Int) Bool {
	var in_s = false
	var i = 0
	var cp_tmp List[Int] = [0]

	while i < n {
		c := raw.get(i).to_int()

		if c == 34 {
			in_s = not in_s
		} else if in_s and c == 92 {
			i += 1
			if i >= n { return false }

			if raw.get(i).to_int() == 117 {
				next_i := decode_u_pair(raw, n, i, cp_tmp)
				if next_i < 0 { return false }

				i = next_i
			}
		}

		i += 1
	}

	return true
}

fn skip_space(raw Bytes, var sc Scanner) Void {
	while sc.pos < sc.n {
		c := raw.get(sc.pos).to_int()

		if c == 32 or c == 10 or c == 13 or c == 9 {
			sc.pos += 1
		} else {
			return
		}
	}
}

fn find_special_str(raw Bytes, n, start Int) Int {
	var i = start

	while i < n {
		c := raw.get(i).to_int()
		if c < 32 or c == 34 or c == 92 { return i }

		i += 1
	}

	return -1
}

fn append_utf8_scalar(var out BytesBuilder, cp Int) Void {
	if cp < 0x80 {
		out.append(cp.to_uint8() or 0)
	} else if cp < 0x800 {
		out.append((0xC0 | (cp >>> 6)).to_uint8() or 0)
		out.append((0x80 | (cp & 0x3F)).to_uint8() or 0)
	} else if cp < 0x10000 {
		out.append((0xE0 | (cp >>> 12)).to_uint8() or 0)
		out.append((0x80 | ((cp >>> 6) & 0x3F)).to_uint8() or 0)
		out.append((0x80 | (cp & 0x3F)).to_uint8() or 0)
	} else {
		out.append((0xF0 | (cp >>> 18)).to_uint8() or 0)
		out.append((0x80 | ((cp >>> 12) & 0x3F)).to_uint8() or 0)
		out.append((0x80 | ((cp >>> 6) & 0x3F)).to_uint8() or 0)
		out.append((0x80 | (cp & 0x3F)).to_uint8() or 0)
	}
}

fn read_string(text String, raw Bytes, var sc Scanner) StrRead {
	start := sc.pos + 1
	end := find_special_str(raw, sc.n, start)
	if end < 0 { return StrRead(ok: false, value: "") }

	if raw.get(end).to_int() == 34 {
		sc.pos = end + 1
		return StrRead(ok: true, value: text.slice(start, end))
	}

	var out = BytesBuilder()
	if end > start { out.append_bytes(raw.view(start, end)) }

	var at = end
	var cp_tmp List[Int] = [0]

	while true {
		ch := raw.get(at).to_int()

		if ch == 34 {
			sc.pos = at + 1
			return StrRead(ok: true, value: out.drain_string() or "")
		}

		if ch != 92 { return StrRead(ok: false, value: "") }

		sc.pos = at + 1
		if sc.pos >= sc.n { return StrRead(ok: false, value: "") }

		e := raw.get(sc.pos).to_int()

		if e == 34 or e == 92 or e == 47 {
			sc.pos += 1
			out.append(e.to_uint8() or 0)
		} else if e == 98 {
			sc.pos += 1
			out.append(8)
		} else if e == 102 {
			sc.pos += 1
			out.append(12)
		} else if e == 110 {
			sc.pos += 1
			out.append(10)
		} else if e == 114 {
			sc.pos += 1
			out.append(13)
		} else if e == 116 {
			sc.pos += 1
			out.append(9)
		} else if e == 117 {
			next_i := decode_u_pair(raw, sc.n, sc.pos, cp_tmp)
			if next_i < 0 { return StrRead(ok: false, value: "") }

			sc.pos = next_i + 1
			append_utf8_scalar(out, cp_tmp[0])
		} else {
			return StrRead(ok: false, value: "")
		}

		nxt := find_special_str(raw, sc.n, sc.pos)
		if nxt < 0 { return StrRead(ok: false, value: "") }

		if nxt > sc.pos { out.append_bytes(raw.view(sc.pos, nxt)) }
		at = nxt
	}
}

fn scan_digits(raw Bytes, n Int, var pos_io List[Int]) Bool {
	start := pos_io[0]
	var i = start

	while i < n {
		c := raw.get(i).to_int()
		if c < 48 or c > 57 { break }

		i += 1
	}

	pos_io[0] = i
	return i > start
}

fn scan_number(raw Bytes, var sc Scanner) Bool {
	var pos_io List[Int] = [sc.pos]
	if pos_io[0] < sc.n and raw.get(pos_io[0]).to_int() == 45 {
		pos_io[0] += 1
	}

	if pos_io[0] >= sc.n {
		sc.pos = pos_io[0]
		return false
	}

	if raw.get(pos_io[0]).to_int() == 48 {
		pos_io[0] += 1
	} else if not scan_digits(raw, sc.n, pos_io) {
		sc.pos = pos_io[0]
		return false
	}

	if pos_io[0] < sc.n and raw.get(pos_io[0]).to_int() == 46 {
		pos_io[0] += 1

		if not scan_digits(raw, sc.n, pos_io) {
			sc.pos = pos_io[0]
			return false
		}
	}

	if (
		pos_io[0] < sc.n
		and (
			raw.get(pos_io[0]).to_int() == 101
			or raw.get(pos_io[0]).to_int() == 69
		)
	) {
		pos_io[0] += 1
		if (
			pos_io[0] < sc.n
			and (
				raw.get(pos_io[0]).to_int() == 43
				or raw.get(pos_io[0]).to_int() == 45
			)
		) {
			pos_io[0] += 1
		}

		if not scan_digits(raw, sc.n, pos_io) {
			sc.pos = pos_io[0]
			return false
		}
	}

	sc.pos = pos_io[0]
	return true
}

fn doc_add(var d JsonDoc, move node JsonNode) Int {
	if d.nodes.length() >= 2147483647 { return MS_STATUS_LIMIT_EXCEEDED }

	id := d.nodes.length()
	d.nodes.append(node)

	fn_len := d.frames.length()

	if fn_len == 0 {
		d.root = id
		return MS_STATUS_OK
	}

	if d.frames[fn_len - 1].arr {
		d.pending.append(id)
		return MS_STATUS_OK
	}

	prev := d.open_m.pop()
	if prev != null {
		d.open_m.append(JsonMember(key: prev.key, val: id))
	}
	return MS_STATUS_OK
}

fn has_dup_keys(d JsonDoc, start, cnt Int) Bool {
	if cnt <= 4 {
		var i = 1

		while i < cnt {
			var j = 0

			while j < i {
				if d.open_m[start + i].key == d.open_m[start + j].key {
					return true
				}

				j += 1
			}

			i += 1
		}

		return false
	}

	var seen = Set[String]()
	var i = 0

	while i < cnt {
		k := d.open_m[start + i].key
		if seen.contains(k) { return true }

		seen.add(k.clone())
		i += 1
	}

	return false
}

fn doc_open(var d JsonDoc, arr Bool) Void {
	st := if arr { d.pending.length() } else { d.open_m.length() }
	d.frames.append(JsonFrame(arr: arr, start: st))
}

fn doc_close(var d JsonDoc, arr Bool) Int {
	fr := d.frames.pop()
	if fr == null { return MS_STATUS_INVALID_DATA }

	if arr {
		n := d.pending.length() - fr.start
		first := d.items.length()
		var i = 0

		while i < n {
			d.items.append(d.pending[fr.start + i])
			i += 1
		}

		d.pending.truncate(fr.start)
		return doc_add(d, JsonNode(kind: KIND_ARRAY, first: first, count: n, text: ""))
	}

	n := d.open_m.length() - fr.start
	if has_dup_keys(d, fr.start, n) { return MS_STATUS_INVALID_DATA }

	first := d.members.length()
	drained := d.open_m.drain(fr.start, d.open_m.length())
	d.members.append_all(drained)
	return doc_add(d, JsonNode(kind: KIND_OBJECT, first: first, count: n, text: ""))
}

fn scan_member_key(text String, raw Bytes, var sc Scanner, var d JsonDoc) Int {
	skip_space(raw, sc)
	if sc.pos >= sc.n or raw.get(sc.pos).to_int() != 34 {
		return MS_STATUS_INVALID_DATA
	}

	r := read_string(text, raw, sc)
	if not r.ok { return MS_STATUS_INVALID_DATA }

	skip_space(raw, sc)
	if sc.pos >= sc.n or raw.get(sc.pos).to_int() != 58 {
		return MS_STATUS_INVALID_DATA
	}

	sc.pos += 1
	d.open_m.append(JsonMember(key: r.value, val: 0))
	return MS_STATUS_OK
}

fn starts_with_bytes(raw Bytes, n, pos Int, target String) Bool {
	tb := target.view_bytes()
	tn := tb.length()
	if pos + tn > n { return false }

	var i = 0

	while i < tn {
		if raw.get(pos + i) != tb.get(i) { return false }

		i += 1
	}

	return true
}

fn scan_doc(text String, raw Bytes, var sc Scanner, var d JsonDoc) Int {
	while true {
		sc.count += 1

		if sc.count > sc.max_values {
			sc.limit_hit = true
			return MS_STATUS_LIMIT_EXCEEDED
		}

		skip_space(raw, sc)
		if sc.pos >= sc.n { return MS_STATUS_INVALID_DATA }

		c := raw.get(sc.pos).to_int()
		var st = MS_STATUS_INVALID_DATA

		if c == 91 or c == 123 {
			if sc.open.length() + 1 > sc.max_depth {
				sc.limit_hit = true
				return MS_STATUS_LIMIT_EXCEEDED
			}

			sc.pos += 1
			skip_space(raw, sc)

			arr := c == 91
			doc_open(d, arr)

			closer := if arr { 93 } else { 125 }

			if sc.pos < sc.n and raw.get(sc.pos).to_int() == closer {
				sc.pos += 1
				st = doc_close(d, arr)
			} else {
				if not arr {
					kst := scan_member_key(text, raw, sc, d)
					if kst != MS_STATUS_OK { return kst }
				}

				sc.open.append(c)
				continue
			}
		} else if c == 110 or c == 116 or c == 102 {
			lit := if c == 110 { "null" } else if c == 116 { "true" } else { "false" }

			if starts_with_bytes(raw, sc.n, sc.pos, lit) {
				sc.pos += lit.length()

				if c == 110 {
					st = doc_add(
						d,
						JsonNode(
							kind: KIND_NULL,
							first: 0,
							count: 0,
							text: "",
						),
					)
				} else {
					st = doc_add(
						d,
						JsonNode(
							kind: KIND_BOOL,
							first: if c == 116 { 1 } else { 0 },
							count: 0,
							text: "",
						),
					)
				}
			}
		} else if c == 34 {
			rs := read_string(text, raw, sc)
			if rs.ok {
				st = doc_add(
					d,
					JsonNode(
						kind: KIND_STRING,
						first: 0,
						count: 0,
						text: rs.value,
					),
				)
			}
		} else if c == 45 or (c >= 48 and c <= 57) {
			s := sc.pos
			if scan_number(raw, sc) {
				st = doc_add(
					d,
					JsonNode(
						kind: KIND_NUMBER,
						first: 0,
						count: 0,
						text: text.slice(s, sc.pos),
					),
				)
			}
		}

		if st != MS_STATUS_OK { return st }

		while not sc.open.is_empty() {
			opener := sc.open[sc.open.length() - 1]
			skip_space(raw, sc)
			if sc.pos >= sc.n { return MS_STATUS_INVALID_DATA }

			sep := raw.get(sc.pos).to_int()
			sc.pos += 1

			closer := if opener == 91 { 93 } else { 125 }

			if sep == closer {
				void sc.open.pop()

				cst := doc_close(d, opener == 91)
				if cst == MS_STATUS_INVALID_DATA { sc.duplicate = true }
				if cst != MS_STATUS_OK { return cst }

				continue
			}

			if sep != 44 { return MS_STATUS_INVALID_DATA }

			if opener == 123 {
				kst := scan_member_key(text, raw, sc, d)
				if kst != MS_STATUS_OK { return kst }
			}

			break
		}

		if (
			sc.open.is_empty()
			and (
				sc.pos == 0
				or (
					raw.get(sc.pos - 1).to_int() != 44
					and raw.get(sc.pos - 1).to_int() != 58
				)
			)
		) { return MS_STATUS_OK }
	}
}

fn hex4_upper(cp Int) String {
	digits := HEX_UPPER.view_bytes()
	var out = BytesBuilder()
	out.append(digits.get((cp >>> 12) & 15))
	out.append(digits.get((cp >>> 8) & 15))
	out.append(digits.get((cp >>> 4) & 15))
	out.append(digits.get(cp & 15))
	return out.drain_string() or "0000"
}

fn json_explain(text String, raw Bytes, stop_at Int, duplicate Bool) String {
	n := raw.length()
	var at = if stop_at < n { stop_at } else { n }
	while at > 0 and at < n and (raw.get(at).to_int() & 0xC0) == 0x80 {
		at -= 1
	}

	var nl = 0
	var ls = 0
	var i = 0

	while i < at {
		if raw.get(i).to_int() == 10 {
			nl += 1
			ls = i + 1
		}

		i += 1
	}

	var col = 1
	var j = ls

	while j < at {
		if (raw.get(j).to_int() & 0xC0) != 0x80 { col += 1 }
		j += 1
	}

	line := nl + 1
	if duplicate {
		return f"line {line}, column {col}: duplicate object key"
	}
	if at == n {
		return f"line {line}, column {col}: unexpected end of input"
	}

	cp := text.scalar_at(at)
	if cp < 0x20 or (cp >= 0x7F and cp <= 0x9F) {
		return f"line {line}, column {col}: unexpected character U+{hex4_upper(cp)}"
	}

	b0 := raw.get(at).to_int()
	w := if b0 < 0x80 {
		1
	} else if b0 < 0xE0 {
		2
	} else if b0 < 0xF0 {
		3
	} else {
		4
	}
	ch := text.slice(at, at + w)
	return f"line {line}, column {col}: unexpected character `{ch}`"
}

fn scan_into_doc(
	text String,
	max_depth,
	max_values Int,
	var d JsonDoc,
	err Ptr[Void]?,
) Int {
	raw := text.view_bytes()
	var sc = Scanner(
		n: raw.length(),
		pos: 0,
		count: 0,
		max_depth: max_depth,
		max_values: max_values,
		limit_hit: false,
		duplicate: false,
		open: [],
	)
	var st = scan_doc(text, raw, sc, d)

	if st == MS_STATUS_OK {
		skip_space(raw, sc)
		if sc.pos != sc.n { st = MS_STATUS_INVALID_DATA }
	}

	if st == MS_STATUS_OK { return MS_STATUS_OK }

	out_st := if (sc.limit_hit or st == MS_STATUS_LIMIT_EXCEEDED) and unicode_valid(
		raw,
		sc.n,
	) { MS_STATUS_LIMIT_EXCEEDED } else { MS_STATUS_INVALID_DATA }
	if out_st == MS_STATUS_INVALID_DATA and err != null {
		msstd_sh_set_str(err, json_explain(text, raw, sc.pos, sc.duplicate))
	}
	return out_st
}

fn doc_child(d JsonDoc, id, idx Int) Int {
	nd := d.nodes[id]
	if nd.kind == KIND_ARRAY { return d.items[nd.first + idx] }

	return d.members[nd.first + idx].val
}

fn doc_key(d JsonDoc, id, idx Int) String {
	nd := d.nodes[id]
	return d.members[nd.first + idx].key.clone()
}

fn abort_tree(var frames List[TreeFrame], desc ConstPtr[Void]) Void {
	while not frames.is_empty() {
		fr := frames.pop()

		if fr != null {
			if fr.is_arr {
				void msstd_jr_tree_arr_op(2, fr.container, desc, fr.idx, 0, null)
			} else {
				void msstd_jr_tree_map_op(3, fr.container, desc, "", 0, null)

				slot := fr.item_slot
				if slot != null { ms_free(slot) }
			}
		}
	}
}

fn open_tree_frame(
	d JsonDoc,
	node_id,
	elem_size Int,
	desc ConstPtr[Void],
	target Ptr[Void],
) TreeFrame {
	nd := d.nodes[node_id]
	if nd.kind == KIND_ARRAY {
		return TreeFrame(
			node_id: node_id,
			is_arr: true,
			container: msstd_jr_tree_arr_op(
				0,
				null,
				null,
				elem_size,
				nd.count,
				null,
			) or target,
			count: nd.count,
			idx: 0,
			target: target,
			item_slot: null,
		)
	}

	return TreeFrame(
		node_id: node_id,
		is_arr: false,
		container: msstd_jr_tree_map_op(
			0,
			null,
			desc,
			"",
			nd.count,
			null,
		) or target,
		count: nd.count,
		idx: 0,
		target: target,
		item_slot: jr_alloc(elem_size),
	)
}

fn build_tree(d JsonDoc, root_id Int, desc, ctor ConstPtr[Void], out Ptr[Void]) Bool {
	elem_size := jr_desc_size(desc)
	root_nd := d.nodes[root_id]

	if root_nd.kind <= KIND_STRING {
		msstd_jr_ctor_prim(
			ctor,
			root_nd.kind,
			if root_nd.first != 0 { 1 } else { 0 },
			root_nd.text,
			out,
		)
		return true
	}

	var frames List[TreeFrame] = [open_tree_frame(d, root_id, elem_size, desc, out)]

	while not frames.is_empty() {
		top_idx := frames.length() - 1
		fr := frames[top_idx]

		if fr.idx < fr.count {
			cid := doc_child(d, fr.node_id, fr.idx)
			cnd := d.nodes[cid]
			dst := if fr.is_arr {
				jr_ptr_field(fr.container, elem_size, fr.idx)
			} else {
				fr.item_slot or fr.target
			}
			if not fr.is_arr { jr_zero(dst, elem_size) }

			if cnd.kind <= KIND_STRING {
				msstd_jr_ctor_prim(
					ctor,
					cnd.kind,
					if cnd.first != 0 { 1 } else { 0 },
					cnd.text,
					dst,
				)

				if not fr.is_arr {
					k := doc_key(d, fr.node_id, fr.idx)

					if msstd_jr_tree_map_op(1, fr.container, desc, k, 0, dst) == null {
						abort_tree(frames, desc)
						return false
					}
				}

				frames[top_idx] = TreeFrame(
					node_id: fr.node_id,
					is_arr: fr.is_arr,
					container: fr.container,
					count: fr.count,
					idx: fr.idx + 1,
					target: fr.target,
					item_slot: fr.item_slot,
				)
			} else {
				frames.append(open_tree_frame(d, cid, elem_size, desc, dst))
			}

			continue
		}

		done := frames.pop()

		if done != null {
			if done.is_arr {
				void msstd_jr_tree_arr_op(
					1,
					done.container,
					ctor,
					done.count,
					0,
					done.target,
				)
			} else {
				void msstd_jr_tree_map_op(2, done.container, ctor, "", 0, done.target)

				sl := done.item_slot
				if sl != null { ms_free(sl) }
			}
		}

		if frames.is_empty() { return true }

		p_idx := frames.length() - 1
		p := frames[p_idx]

		if not p.is_arr {
			k := doc_key(d, p.node_id, p.idx)
			val_sl := p.item_slot or p.target

			if msstd_jr_tree_map_op(1, p.container, desc, k, 0, val_sl) == null {
				abort_tree(frames, desc)
				return false
			}
		}

		frames[p_idx] = TreeFrame(
			node_id: p.node_id,
			is_arr: p.is_arr,
			container: p.container,
			count: p.count,
			idx: p.idx + 1,
			target: p.target,
			item_slot: p.item_slot,
		)
	}

	return true
}

fn kind_word(k Int) String {
	if k == KIND_NULL { return "null" }
	if k == KIND_BOOL { return "boolean" }
	if k == KIND_NUMBER { return "number" }
	if k == KIND_STRING { return "string" }
	if k == KIND_ARRAY { return "array" }
	if k == KIND_OBJECT { return "object" }

	return "value"
}

fn format_mismatch(d JsonDoc) String {
	var found = d.root == d.err_node
	var stk List[DfsFrame] = []
	if not found {
		stk.append(DfsFrame(nd: d.root, next: 0))
	}

	while not found and not stk.is_empty() {
		top_i := stk.length() - 1
		top := stk[top_i]
		nd := d.nodes[top.nd]
		cnt := if nd.kind == KIND_ARRAY or nd.kind == KIND_OBJECT {
			nd.count
		} else {
			0
		}

		if top.next >= cnt {
			void stk.pop()
			continue
		}

		child := doc_child(d, top.nd, top.next)
		stk[top_i] = DfsFrame(nd: top.nd, next: top.next + 1)
		stk.append(DfsFrame(nd: child, next: 0))
		found = child == d.err_node
	}

	if not d.has_err or not found { return "invalid data" }

	var path = "invalid data: at $"
	var lv = 0

	while lv + 1 < stk.length() {
		fr := stk[lv]

		if d.nodes[fr.nd].kind == KIND_ARRAY {
			path += f"[{fr.next - 1}]"
		} else {
			path += f".{doc_key(d, fr.nd, fr.next - 1)}"
		}

		lv += 1
	}

	fnd := kind_word(d.nodes[d.err_node].kind)
	if d.err_code == WHY_TYPE {
		return f"{path}: {fnd} does not fit {d.err_text}"
	}
	if d.err_code == WHY_KIND {
		return f"{path}: expected {d.err_text}, found {fnd}"
	}
	if d.err_code == WHY_MISSING {
		return f"{path}: missing field \"{d.err_text}\""
	}
	if d.err_code == WHY_UNKNOWN {
		return f"{path}: unknown field"
	}

	return f"{path}: {fnd} is not a known variant"
}

fn mismatch(var d JsonDoc, id, code Int, txt String) Bool {
	d.has_err = true
	d.err_node = id
	d.err_code = code
	d.err_text = txt.clone()
	return false
}

fn type_name(table ConstPtr[Void], s_kind, s_name Int) String {
	if s_name != 4294967295 { return sh_str_at(table, s_name) }
	if s_kind == SH_BOOL { return "Bool" }
	if s_kind == SH_INT { return "Int" }
	if s_kind == SH_UINT { return "UInt" }
	if s_kind == SH_FLOAT { return "Float" }
	if s_kind == SH_STRING { return "String" }
	if s_kind == SH_BYTES { return "Bytes" }
	if s_kind == SH_LIST { return "List" }
	if s_kind == SH_MAP { return "Map" }
	if s_kind == SH_SET { return "Set" }

	return "value"
}

fn misfit(var d JsonDoc, table ConstPtr[Void], s_kind, s_name, id Int) Bool {
	return mismatch(d, id, WHY_TYPE, type_name(table, s_kind, s_name))
}

fn expect_kind(var d JsonDoc, id, k Int) Bool {
	if d.nodes[id].kind == k { return true }
	return mismatch(d, id, WHY_KIND, kind_word(k))
}

fn member_offset(raw UInt32) Int {
	v := raw.to_int()
	if v >= 2147483648 { return v - 4294967296 }

	return v
}

fn parse_u64_span(s String) U64Res {
	raw := s.view_bytes()
	n := raw.length()
	var i = 0
	var neg = false

	if i < n {
		c0 := raw.get(i).to_int()

		if c0 == 43 or c0 == 45 {
			neg = c0 == 45
			i += 1
		}
	}

	if i == n { return U64Res(ok: false, neg: false, mag: 0) }

	max_u UInt64 := 18446744073709551615
	ten UInt64 := 10
	var v UInt64 = 0

	while i < n {
		c := raw.get(i).to_int()
		if c < 48 or c > 57 { return U64Res(ok: false, neg: false, mag: 0) }

		d := (c - 48).to_uint64() or 0
		if v > (max_u - d) / ten { return U64Res(ok: false, neg: false, mag: 0) }

		v = v * ten + d
		i += 1
	}

	return U64Res(ok: true, neg: neg, mag: v)
}

fn parse_i64_span(s String) I64Res {
	r := parse_u64_span(s)
	if not r.ok { return I64Res(ok: false, val: 0) }

	max_pos UInt64 := 9223372036854775807
	min_mag UInt64 := 9223372036854775808
	lim := if r.neg { min_mag } else { max_pos }
	if r.mag > lim { return I64Res(ok: false, val: 0) }

	if r.neg {
		if r.mag == min_mag { return I64Res(ok: true, val: -9223372036854775807 - 1) }
		return I64Res(ok: true, val: -(r.mag.to_int() or 0))
	}

	return I64Res(ok: true, val: r.mag.to_int() or 0)
}

fn valid_float_text(s String) Bool {
	raw := s.view_bytes()
	n := raw.length()
	var i = 0
	if i < n and (raw.get(i).to_int() == 43 or raw.get(i).to_int() == 45) {
		i += 1
	}

	var w = 0

	while i < n and raw.get(i).to_int() >= 48 and raw.get(i).to_int() <= 57 {
		i += 1
		w += 1
	}

	var f = 0

	if i < n and raw.get(i).to_int() == 46 {
		i += 1

		while i < n and raw.get(i).to_int() >= 48 and raw.get(i).to_int() <= 57 {
			i += 1
			f += 1
		}
	}

	if w + f == 0 { return false }

	if i < n and (raw.get(i).to_int() == 101 or raw.get(i).to_int() == 69) {
		i += 1
		if i < n and (raw.get(i).to_int() == 43 or raw.get(i).to_int() == 45) {
			i += 1
		}

		var e = 0

		while i < n and raw.get(i).to_int() >= 48 and raw.get(i).to_int() <= 57 {
			i += 1
			e += 1
		}

		if e == 0 { return false }
	}

	return i == n
}

fn find_member(
	table ConstPtr[Void],
	first,
	cnt Int,
	name String,
	var mem_buf List[UInt32],
) Int {
	var i = 0

	while i < cnt {
		sh_member(table, first + i, mem_buf)
		if sh_str_at(table, mem_buf[0].to_int()) == name { return i }

		i += 1
	}

	return -1
}

fn decode_fields(
	var d JsonDoc,
	table ConstPtr[Void],
	strict Bool,
	first,
	cnt,
	id Int,
	base Ptr[Void],
	depth Int,
	var sh_buf,
	mem_buf List[UInt32],
) Bool {
	nd := d.nodes[id]
	obj_cnt := nd.count
	var i = 0

	while i < cnt {
		sh_member(table, first + i, mem_buf)

		f_name_off := mem_buf[0].to_int()
		f_shape := mem_buf[1].to_int()
		f_off := member_offset(mem_buf[2])
		f_flags := mem_buf[6].to_int()
		fname := sh_str_at(table, f_name_off)
		sh_shape(table, f_shape, sh_buf)

		fs_kind := sh_buf[0].to_int() & 255
		slot := msstd_sh_add(base.as_const(), f_off)
		var found = -1
		var j = 0

		while j < obj_cnt {
			if doc_key(d, id, j) == fname {
				found = j
				break
			}

			j += 1
		}

		var built = true

		if found >= 0 {
			built = decode_with(
				d,
				table,
				f_shape,
				doc_child(d, id, found),
				slot,
				depth + 1,
				sh_buf,
				mem_buf,
				strict,
			)
		} else if (
			(f_flags & SH_MEMBER_DEFAULT) != 0
			and msstd_jr_run_default(
				table,
				first + i,
				slot,
				base.as_const(),
			) != 0
		) {
			built = true
		} else if fs_kind != SH_OPTIONAL and fs_kind != SH_VOID {
			built = mismatch(d, id, WHY_MISSING, fname)
		}

		if not built {
			var done = 0

			while done < i {
				sh_member(table, first + done, mem_buf)

				e_shape := mem_buf[1].to_int()
				e_off := member_offset(mem_buf[2])
				msstd_jr_drop_slot(table, e_shape, msstd_sh_add(base.as_const(), e_off))
				done += 1
			}

			return false
		}

		i += 1
	}

	return true
}

fn check_unknown_fields(
	var d JsonDoc,
	table ConstPtr[Void],
	first,
	cnt,
	id Int,
	var mem_buf List[UInt32],
) Bool {
	obj_cnt := d.nodes[id].count
	var i = 0

	while i < obj_cnt {
		if find_member(table, first, cnt, doc_key(d, id, i), mem_buf) < 0 {
			return mismatch(d, id, WHY_UNKNOWN, "")
		}

		i += 1
	}

	return true
}

fn decode_fields_checked(
	var d JsonDoc,
	table ConstPtr[Void],
	strict Bool,
	first,
	cnt,
	id Int,
	base Ptr[Void],
	depth Int,
	var sh_buf,
	mem_buf List[UInt32],
) Bool {
	if strict and not check_unknown_fields(d, table, first, cnt, id, mem_buf) {
		return false
	}
	return decode_fields(d, table, strict, first, cnt, id, base, depth, sh_buf, mem_buf)
}

fn decode_map(
	var d JsonDoc,
	table ConstPtr[Void],
	shape_idx,
	s_name,
	k_idx,
	v_idx,
	id Int,
	slot Ptr[Void],
	depth Int,
	var sh_buf,
	mem_buf List[UInt32],
	strict Bool,
) Bool {
	if not expect_kind(d, id, KIND_OBJECT) { return false }

	sh_shape(table, k_idx, sh_buf)

	kw0 := sh_buf[0].to_int()
	k_kind := kw0 & 255
	k_flags := (kw0 >>> 8) & 255
	k_sz := sh_buf[1].to_int()
	k_first := sh_buf[3].to_int()
	k_count := sh_buf[4].to_int()
	k_extra := sh_buf[7].to_int()
	sh_shape(table, v_idx, sh_buf)

	v_sz := sh_buf[1].to_int()
	cnt := d.nodes[id].count
	void msstd_jr_map_op(0, slot, table, k_idx, v_idx, cnt, null, null)

	k_sl := jr_alloc(k_sz)
	v_sl := jr_alloc(v_sz)
	var ok = true
	var i = 0

	while i < cnt and ok {
		kn := doc_key(d, id, i)
		jr_zero(k_sl, k_sz)

		var named = false

		if k_kind == SH_STRING {
			msstd_sh_set_str(k_sl, kn)
			named = true
		} else if k_kind == SH_INT {
			ir := parse_i64_span(kn)

			if ir.ok {
				jr_write_int(k_sl, k_sz, ir.val)
				named = true
			}
		} else if k_kind == SH_BOOL and (kn == "true" or kn == "false") {
			jr_write_u8(k_sl, if kn == "true" { 1 } else { 0 })
			named = true
		} else if k_kind == SH_ALTERNATIVE {
			idx := find_member(table, k_first, k_count, kn, mem_buf)

			if idx >= 0 {
				sh_member(table, k_first + idx, mem_buf)

				if mem_buf[5].to_int() == 0 {
					jr_write_alt_tag(k_sl, k_flags, k_extra, mem_buf[3])
					named = true
				}
			}
		}

		if not named {
			ok = misfit(d, table, SH_MAP, s_name, id)
			break
		}

		jr_zero(v_sl, v_sz)

		cid := doc_child(d, id, i)

		if not decode_with(
			d,
			table,
			v_idx,
			cid,
			v_sl,
			depth + 1,
			sh_buf,
			mem_buf,
			strict,
		) {
			msstd_jr_drop_slot(table, k_idx, k_sl)
			ok = false
		} else if msstd_jr_map_op(1, slot, table, k_idx, v_idx, 0, k_sl, v_sl) == 0 {
			ok = misfit(d, table, SH_MAP, s_name, id)
		}

		i += 1
	}

	ms_free(k_sl)
	ms_free(v_sl)

	if not ok {
		void msstd_jr_map_op(2, slot, table, k_idx, v_idx, 0, null, null)
		return false
	}

	return true
}

fn decode_with(
	var d JsonDoc,
	table ConstPtr[Void],
	shape_idx,
	id Int,
	slot Ptr[Void],
	depth Int,
	var sh_buf,
	mem_buf List[UInt32],
	strict Bool,
) Bool {
	sh_shape(table, shape_idx, sh_buf)

	w0 := sh_buf[0].to_int()
	s_kind := w0 & 255
	s_flags := (w0 >>> 8) & 255
	s_size := sh_buf[1].to_int()
	s_name := sh_buf[2].to_int()
	s_first := sh_buf[3].to_int()
	s_count := sh_buf[4].to_int()
	s_elem := sh_buf[5].to_int()
	s_value := sh_buf[6].to_int()
	s_extra := sh_buf[7]
	if depth >= MAX_DECODE_DEPTH {
		return misfit(d, table, s_kind, s_name, id)
	}

	if (s_flags & SH_FLAG_JSON_TREE) != 0 {
		hooks := sh_opt_cptr(table, 8)

		if hooks != null {
			hk := msstd_sh_add(hooks, shape_idx * 40).as_const()
			desc := sh_opt_cptr(hk, 0)
			ctor := sh_opt_cptr(hk, 32)

			if desc != null and ctor != null {
				if not jr_desc_valid(desc) {
					return misfit(d, table, s_kind, s_name, id)
				}
				if not build_tree(d, id, desc, ctor, slot) {
					return misfit(d, table, s_kind, s_name, id)
				}

				return true
			}
		}
	}

	n_kind := d.nodes[id].kind
	n_first := d.nodes[id].first
	n_count := d.nodes[id].count

	if s_kind == SH_BOOL {
		if not expect_kind(d, id, KIND_BOOL) { return false }

		jr_write_u8(slot, if n_first != 0 { 1 } else { 0 })
		return true
	}

	if s_kind == SH_INT or s_kind == SH_UINT {
		if not expect_kind(d, id, KIND_NUMBER) { return false }

		if s_kind == SH_UINT and s_size == 8 {
			if d.nodes[id].text.starts_with("-") {
				return misfit(d, table, s_kind, s_name, id)
			}

			ur := parse_u64_span(d.nodes[id].text)
			if not ur.ok { return misfit(d, table, s_kind, s_name, id) }

			jr_write_u64(slot, ur.mag)
			return true
		}

		ir := parse_i64_span(d.nodes[id].text)
		if not ir.ok { return misfit(d, table, s_kind, s_name, id) }

		if s_size < 8 {
			lo := if s_kind == SH_UINT {
				0
			} else if s_size == 1 {
				-128
			} else if s_size == 2 {
				-32768
			} else {
				-2147483648
			}
			hi := if s_kind == SH_UINT {
				if s_size == 1 { 255 } else if s_size == 2 { 65535 } else { 4294967295 }
			} else if s_size == 1 {
				127
			} else if s_size == 2 {
				32767
			} else {
				2147483647
			}
			if ir.val < lo or ir.val > hi {
				return misfit(d, table, s_kind, s_name, id)
			}
		}

		jr_write_int(slot, s_size, ir.val)
		return true
	}

	if s_kind == SH_FLOAT {
		if not expect_kind(d, id, KIND_NUMBER) { return false }
		if not valid_float_text(d.nodes[id].text) {
			return misfit(d, table, s_kind, s_name, id)
		}

		cs_res := c_str(d.nodes[id].text)
		if cs_res.is_error() { return misfit(d, table, s_kind, s_name, id) }

		cs := cs_res.get()

		if s_size == 4 {
			fv := strtof(cs.pointer(), null)
			if not fv.is_finite() { return misfit(d, table, s_kind, s_name, id) }

			var x = fv
			void memcpy(slot, const_pointer_to(x), 4)
		} else {
			dv := strtod(cs.pointer(), null)
			if not dv.is_finite() { return misfit(d, table, s_kind, s_name, id) }

			var x = dv
			void memcpy(slot, const_pointer_to(x), 8)
		}

		return true
	}

	if s_kind == SH_STRING {
		if not expect_kind(d, id, KIND_STRING) { return false }

		msstd_sh_set_str(slot, d.nodes[id].text)
		return true
	}

	if s_kind == SH_BYTES {
		if not expect_kind(d, id, KIND_STRING) { return false }

		dec := base64_decode(d.nodes[id].text)

		if bs := dec {
			msstd_sh_set_bytes(slot, bs)
			return true
		} else {
			return misfit(d, table, s_kind, s_name, id)
		}
	}

	if s_kind == SH_LIST {
		if not expect_kind(d, id, KIND_ARRAY) { return false }

		cnt := n_count
		var el_sz = 0
		msstd_jr_list_op(0, slot, table, s_elem, cnt, pointer_to(el_sz))

		var i = 0

		while i < cnt {
			item := jr_ptr_field(slot, el_sz, i)
			jr_zero(item, el_sz)

			if not decode_with(
				d,
				table,
				s_elem,
				doc_child(d, id, i),
				item,
				depth + 1,
				sh_buf,
				mem_buf,
				strict,
			) {
				msstd_jr_list_op(1, slot, table, s_elem, 0, pointer_to(el_sz))
				return false
			}

			jr_list_set_len(slot, i + 1)
			i += 1
		}

		return true
	}

	if s_kind == SH_SET {
		if not expect_kind(d, id, KIND_ARRAY) { return false }

		cnt := n_count
		sh_shape(table, s_elem, sh_buf)

		k_sz := sh_buf[1].to_int()
		void msstd_jr_map_op(0, slot, table, s_elem, -1, cnt, null, null)

		item := jr_alloc(k_sz)
		var i = 0

		while i < cnt {
			jr_zero(item, k_sz)

			if not decode_with(
				d,
				table,
				s_elem,
				doc_child(d, id, i),
				item,
				depth + 1,
				sh_buf,
				mem_buf,
				strict,
			) {
				void msstd_jr_map_op(2, slot, table, s_elem, -1, 0, null, null)
				ms_free(item)
				return false
			}

			void msstd_jr_map_op(1, slot, table, s_elem, -1, 0, item, item)
			i += 1
		}

		ms_free(item)
		return true
	}

	if s_kind == SH_MAP {
		return decode_map(
			d,
			table,
			shape_idx,
			s_name,
			s_elem,
			s_value,
			id,
			slot,
			depth,
			sh_buf,
			mem_buf,
			strict,
		)
	}

	if s_kind == SH_OPTIONAL {
		if n_kind == KIND_NULL { return true }

		nullable := (s_flags & SH_FLAG_NULLABLE) != 0

		if (s_flags & SH_FLAG_HEAP_PAYLOAD) != 0 {
			sh_shape(table, s_elem, sh_buf)

			blk := jr_alloc(sh_buf[1].to_int())

			if not decode_with(
				d,
				table,
				s_elem,
				id,
				blk,
				depth + 1,
				sh_buf,
				mem_buf,
				strict,
			) {
				ms_free(blk)
				return false
			}

			jr_write_ptr(slot, blk)
			return true
		}

		off := if nullable { 0 } else { member_offset(s_extra) }
		target := if off == 0 { slot } else { msstd_sh_add(slot.as_const(), off) }
		if not decode_with(
			d,
			table,
			s_elem,
			id,
			target,
			depth + 1,
			sh_buf,
			mem_buf,
			strict,
		) { return false }

		if not nullable { jr_write_u8(slot, 1) }
		return true
	}

	if s_kind == SH_RECORD or s_kind == SH_ALTERNATIVE {
		boxed := (s_flags & SH_FLAG_BOXED) != 0
		base := if boxed { jr_alloc(s_value) } else { slot }
		var ok = false

		if s_kind == SH_RECORD {
			if expect_kind(d, id, KIND_OBJECT) {
				ok = decode_fields_checked(
					d,
					table,
					strict,
					s_first,
					s_count,
					id,
					base,
					depth,
					sh_buf,
					mem_buf,
				)
			}
		} else {
			var idx = -1
			var pay = 0
			var has_pay = false

			if n_kind == KIND_STRING {
				idx = find_member(table, s_first, s_count, d.nodes[id].text, mem_buf)
			} else if n_kind == KIND_OBJECT and n_count == 1 {
				pay = doc_child(d, id, 0)
				has_pay = true
				idx = find_member(table, s_first, s_count, doc_key(d, id, 0), mem_buf)
			}

			if idx < 0 {
				ok = mismatch(d, id, WHY_VARIANT, "")
			} else {
				sh_member(table, s_first + idx, mem_buf)

				wh_tag := mem_buf[3]
				wh_first := mem_buf[4].to_int()
				wh_count := mem_buf[5].to_int()

				if (wh_count == 0) == has_pay {
					ok = misfit(d, table, s_kind, s_name, id)
				} else if not has_pay {
					jr_write_alt_tag(base, s_flags, s_extra.to_int(), wh_tag)
					ok = true
				} else if (
					expect_kind(d, pay, KIND_OBJECT)
					and decode_fields_checked(
						d,
						table,
						strict,
						wh_first,
						wh_count,
						pay,
						base,
						depth,
						sh_buf,
						mem_buf,
					)
				) {
					jr_write_alt_tag(base, s_flags, s_extra.to_int(), wh_tag)
					ok = true
				}
			}
		}

		if not boxed { return ok }

		if not ok {
			ms_free(base)
			return false
		}

		jr_write_ptr(slot, base)
		return true
	}

	if s_kind == SH_DECIMAL {
		if not expect_kind(d, id, KIND_NUMBER) { return false }
		if msstd_decimal_parse(d.nodes[id].text, slot) == 0 { return true }

		return misfit(d, table, s_kind, s_name, id)
	}

	if s_kind == SH_BIGINT {
		if not expect_kind(d, id, KIND_NUMBER) { return false }

		var big Ptr[Void]? = null

		if msstd_bigint_parse_dec(d.nodes[id].text, pointer_to(big)) == 0 {
			b := big

			if b != null {
				jr_write_ptr(slot, b)
				return true
			}
		}

		return misfit(d, table, s_kind, s_name, id)
	}

	if s_kind == SH_OBJECT {
		res := msstd_jr_parse_object(
			table,
			shape_idx,
			if n_kind == KIND_STRING { 1 } else { 0 },
			d.nodes[id].text,
			slot,
		)
		if res == 1 { return true }
		if res == -2 { return expect_kind(d, id, KIND_STRING) }

		return misfit(d, table, s_kind, s_name, id)
	}

	return misfit(d, table, s_kind, s_name, id)
}

fn empty_doc() JsonDoc {
	return JsonDoc(
		nodes: [],
		items: [],
		members: [],
		pending: [],
		open_m: [],
		frames: [],
		root: 0,
		has_err: false,
		err_node: 0,
		err_code: 0,
		err_text: "",
	)
}

fn cb_parse_tree(
	text_ptr ConstPtr[Void],
	has_b UInt8,
	max_b Int64,
	has_d UInt8,
	max_d Int64,
	has_v UInt8,
	max_v Int64,
	desc,
	ctor ConstPtr[Void],
	out Ptr[Void],
	err Ptr[Void]?,
) UInt8 {
	text := msstd_sh_read_str(text_ptr)
	lim := check_limits(text.length(), has_b, max_b, has_d, max_d, has_v, max_v)
	if lim.status != MS_STATUS_OK { return lim.status.to_uint8() or 0 }
	if not jr_desc_valid(desc) { return MS_STATUS_FAILED.to_uint8() or 0 }

	var doc = empty_doc()
	st := scan_into_doc(text, lim.max_depth, lim.max_values, doc, err)
	if st != MS_STATUS_OK { return st.to_uint8() or 0 }
	if doc.nodes.is_empty() { return MS_STATUS_FAILED.to_uint8() or 0 }
	if build_tree(doc, doc.root, desc, ctor, out) {
		return MS_STATUS_OK.to_uint8() or 0
	}

	return MS_STATUS_FAILED.to_uint8() or 0
}

fn cb_decode(
	table,
	text_ptr ConstPtr[Void],
	has_b UInt8,
	max_b Int64,
	has_d UInt8,
	max_d Int64,
	has_v UInt8,
	max_v Int64,
	ignore_unknown UInt8,
	out Ptr[Void],
	err Ptr[Void]?,
) UInt8 {
	text := msstd_sh_read_str(text_ptr)
	lim := check_limits(text.length(), has_b, max_b, has_d, max_d, has_v, max_v)
	if lim.status != MS_STATUS_OK { return lim.status.to_uint8() or 0 }

	var doc = empty_doc()
	st := scan_into_doc(text, lim.max_depth, lim.max_values, doc, err)
	if st != MS_STATUS_OK { return st.to_uint8() or 0 }

	var sh_buf List[UInt32] = [0, 0, 0, 0, 0, 0, 0, 0]
	var mem_buf List[UInt32] = [0, 0, 0, 0, 0, 0, 0, 0]
	root := sh_root(table)
	sh_shape(table, root, sh_buf)
	jr_zero(out, sh_buf[1].to_int())

	strict := ignore_unknown == 0
	if decode_with(doc, table, root, doc.root, out, 0, sh_buf, mem_buf, strict) {
		return (MS_STATUS_OK.to_uint8() or 0)
	}

	if err != null { msstd_sh_set_str(err, format_mismatch(doc)) }
	return MS_STATUS_INVALID_DATA.to_uint8() or 0
}

export fn json_read_register() Void {
	if msstd_json_read_ready() != 0 { return }

	msstd_json_read_register(c_fn(cb_parse_tree), c_fn(cb_decode))
}
