// ms: allow_effect ffi
// Raw shape-table, slot and C-ABI plumbing shared by the JSON reader modules.

import (
	ConstPtr, Ptr, const_pointer_to from "@std/c.ms",

	msstd_sh_add from "@std/internal/abi/data.ms",
	memcpy, memset, ms_alloc_zeroed from "@std/internal/c/memory.ms",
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

// The address `off` bytes past `base`.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_at(base ConstPtr[Void], off UInt) Ptr[Void] {
	return msstd_sh_add(base, off.to_int() or 0)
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
fn jr_write_i64(slot Ptr[Void], v Int) Void {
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
		var n = v.to_uint8_wrapping()
		void memcpy(slot, const_pointer_to(n), 1)
	} else if sz == 2 {
		var n = (v & 65535).to_uint16_wrapping()
		void memcpy(slot, const_pointer_to(n), 2)
	} else if sz == 4 {
		var n = (v & 4294967295).to_uint32_wrapping()
		void memcpy(slot, const_pointer_to(n), 4)
	} else {
		jr_write_i64(slot, v)
	}
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_write_alt_tag(base Ptr[Void], flags Int, extra UInt, tag UInt32) Void {
	dst := sh_at(base.as_const(), extra)

	if (flags & SH_FLAG_BYTE_TAG) != 0 {
		jr_write_u8(dst, tag.to_int().to_uint8_wrapping())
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
