// ms: allow_effect ffi
// Raw shape-table, slot and C-ABI plumbing shared by the JSON reader modules.

import (
	Bytes from "@std/bytes.ms",
	CChar, CFn, CInt, CSize, ConstPtr, Ptr, const_pointer_to, list_ptr from "@std/c.ms",
)

export MS_STATUS_OK := 0
export MS_STATUS_INVALID_INPUT := 1
export MS_STATUS_LIMIT_EXCEEDED := 3
export MS_STATUS_INVALID_DATA := 4
export MS_STATUS_FAILED := 11
// A shape index that is absent; the native side reads it as -1.
export NO_SHAPE UInt := 18446744073709551615
export JSON_DEPTH_CEILING UInt := 100000
export MAX_DECODE_DEPTH := 2048
export STRING_MAX_LENGTH UInt := 2147483647
export I64_MAX UInt := 9223372036854775807
export KIND_NULL := 0
export KIND_BOOL := 1
export KIND_NUMBER := 2
export KIND_STRING := 3
export KIND_ARRAY := 4
export KIND_OBJECT := 5
export WHY_TYPE := 0
export WHY_KIND := 1
export WHY_MISSING := 2
export WHY_UNKNOWN := 3
export WHY_VARIANT := 4
export SH_FLAG_BOXED := 1
export SH_FLAG_NULLABLE := 2
export SH_FLAG_BYTE_TAG := 2
export SH_FLAG_HEAP_PAYLOAD := 32
export SH_MEMBER_DEFAULT := 1

// ms: allow MSL143 memcpy copies memory of any C type
export extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

// ms: allow MSL143 memset fills memory of any C type
export extern fn memset(dst Ptr[Void], c CInt, n CSize) Ptr[Void]?

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn ms_alloc_zeroed(size CSize) Ptr[Void]

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn ms_free(ptr Ptr[Void]) Void

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn strtod(s ConstPtr[CChar], end Ptr[Void]?) Float

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn strtof(s ConstPtr[CChar], end Ptr[Void]?) Float32

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn msstd_bigint_parse_dec(s String, out Ptr[Ptr[Void]?]) UInt8

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn msstd_decimal_parse(s String, out Ptr[Void]) UInt8

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn msstd_sh_add(base ConstPtr[Void], off Int) Ptr[Void]

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn msstd_sh_set_str(dst Ptr[Void], s String) Void

// Stores `s` as the failure text of a JSON read: `dst` is the native's `MsErr` slot.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn msstd_sh_set_err(dst Ptr[Void], s String) Void

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn msstd_sh_set_bytes(dst Ptr[Void], b Bytes) Void

export extern fn msstd_json_read_ready() CInt

export extern fn msstd_json_read_register(
	tree_cb,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	decode_cb CFn[fn(ConstPtr[Void]) UInt8],
) Void

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn msstd_sh_read_str(value ConstPtr[Void]) String

export extern fn msstd_jr_parse_object(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	idx UInt,
	is_str CInt,
	s String,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void]
) CInt

export extern fn msstd_jr_run_default(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	mem_idx UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void],
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	base ConstPtr[Void]
) CInt

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn msstd_jr_drop_slot(table ConstPtr[Void], idx UInt, slot Ptr[Void]) Void

export extern fn msstd_jr_list_op(
	op CInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void],
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	elem_idx,
	count UInt,
	elem_size_out Ptr[UInt]
) Void

export extern fn msstd_jr_map_op(
	op CInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void],
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	k_idx,
	v_idx,
	count UInt,
	a,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	b Ptr[Void]?
) CInt

export extern fn msstd_jr_ctor_prim(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	ctor ConstPtr[Void],
	kind Int,
	b UInt8,
	s String,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	out Ptr[Void]
) Void

export extern fn msstd_jr_tree_arr_op(
	op CInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	list_slot Ptr[Void]?,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	arg ConstPtr[Void]?,
	a,
	b UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	out Ptr[Void]?
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
) Ptr[Void]?

export extern fn msstd_jr_tree_map_op(
	op CInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	map_slot Ptr[Void]?,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	desc ConstPtr[Void],
	key String,
	count UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	arg Ptr[Void]?
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
) Ptr[Void]?

// The address `off` bytes past `base`.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_at(base ConstPtr[Void], off UInt) Ptr[Void] {
	return msstd_sh_add(base, off.to_int() or 0)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_u32(p ConstPtr[Void], off UInt) UInt {
	q ConstPtr[UInt32] := sh_at(p, off).as_const()
	return q.read().to_uint64()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_opt_cptr(p ConstPtr[Void], off UInt) ConstPtr[Void]? {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	q ConstPtr[ConstPtr[Void]?] := sh_at(p, off).as_const()
	return q.read()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_img(table ConstPtr[Void]) ConstPtr[Void] {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	p ConstPtr[ConstPtr[Void]?] := table
	return p.read() or table
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_root(table ConstPtr[Void]) UInt {
	return sh_u32(sh_img(table), 28)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_shape(table ConstPtr[Void], idx UInt, var out &List[UInt32]) Void {
	img := sh_img(table)
	sp := sh_at(img, sh_u32(img, 4) + idx * 32).as_const()
	void memcpy(list_ptr(out), sp, 32)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_member(table ConstPtr[Void], idx UInt, var out &List[UInt32]) Void {
	img := sh_img(table)
	mp := sh_at(img, sh_u32(img, 12) + idx * 32).as_const()
	void memcpy(list_ptr(out), mp, 32)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_str_at(table ConstPtr[Void], name_off UInt) String {
	if name_off == 4294967295 { return "" }

	img := sh_img(table)
	cstr ConstPtr[CChar] := sh_at(img, sh_u32(img, 20) + name_off).as_const()
	return cstr.decode_utf8() or ""
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_alloc(size UInt) Ptr[Void] {
	return ms_alloc_zeroed(if size > 0 { size } else { 1 })
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_zero(ptr Ptr[Void], size UInt) Void {
	if size > 0 { void memset(ptr, 0, size) }
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_write_ptr(slot, p Ptr[Void]) Void {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	var x Ptr[Void]? = p
	void memcpy(slot, const_pointer_to(x), 8)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_write_u8(slot Ptr[Void], v UInt8) Void {
	var x = v
	void memcpy(slot, const_pointer_to(x), 1)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_write_i64(slot Ptr[Void], v Int) Void {
	var x = v
	void memcpy(slot, const_pointer_to(x), 8)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_write_u64(slot Ptr[Void], v UInt64) Void {
	var x = v
	void memcpy(slot, const_pointer_to(x), 8)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_write_int(slot Ptr[Void], sz UInt, v Int) Void {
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

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_write_alt_tag(base Ptr[Void], flags Int, extra UInt, tag UInt32) Void {
	dst := sh_at(base.as_const(), extra)

	if (flags & SH_FLAG_BYTE_TAG) != 0 {
		jr_write_u8(dst, (tag.to_int() & 255).to_uint8() or 0)
	} else {
		jr_write_i64(dst, tag.to_int())
	}
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_desc_size(desc ConstPtr[Void]) UInt {
	p ConstPtr[UInt32] := desc
	return p.read().to_uint64()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_desc_valid(desc ConstPtr[Void]) Bool {
	sz := jr_desc_size(desc)
	p ConstPtr[UInt32] := msstd_sh_add(desc, 4).as_const()
	al := p.read()
	return al <= 8 and sz > 0 and (sz % 8) == 0
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_ptr_field(slot Ptr[Void], elem_size, index UInt) Ptr[Void] {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	p Ptr[Ptr[Void]?] := slot
	base := p.read() or slot
	return sh_at(base.as_const(), index * elem_size)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_list_set_len(slot Ptr[Void], n UInt) Void {
	jr_write_u64(sh_at(slot.as_const(), 8), n)
}

// Fields of the C `JsonReadReq` (shape.c): every field is one 8-byte slot.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_i64(p ConstPtr[Void], off Int) Int {
	q ConstPtr[Int] := msstd_sh_add(p, off).as_const()
	return q.read()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_cptr(p ConstPtr[Void], off Int) ConstPtr[Void] {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	q ConstPtr[ConstPtr[Void]?] := msstd_sh_add(p, off).as_const()
	return q.read() or p
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_ptr_field(p ConstPtr[Void], off Int) Ptr[Void] {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	q ConstPtr[Ptr[Void]?] := msstd_sh_add(p, off).as_const()
	return q.read() or msstd_sh_add(p, off)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_opt_ptr_field(p ConstPtr[Void], off Int) Ptr[Void]? {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	q ConstPtr[Ptr[Void]?] := msstd_sh_add(p, off).as_const()
	return q.read()
}
