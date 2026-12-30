// ms: allow_effect ffi

// Reads of the compiled shape image that the JSON writer walks: the shape and member
// tables, optional and alternative layouts, map views and primitive slots.

import (
	CChar, ConstPtr, Ptr, const_pointer_to, list_ptr, pointer_to from "@std/c.ms",

	memcpy, memset, ms_alloc_zeroed from "@std/internal/abi/c.ms",
	ms_os_parse_f32, msstd_bigint_parse_dec, msstd_decimal_parse_slot,
	msstd_sh_set_str from "@std/internal/abi/data.ms",
	msrt_shared_free_shell from "@std/internal/abi/runtime.ms",
	cidr_parse, ip_normalize, ip_pack_u64, ip_parse from "@std/internal/net/ip.ms",
	ptr_byte_add from "@std/internal/runtime/mem.ms",
)

// A shape index that is absent; the native side reads it as -1.
export NO_SHAPE UInt := 18446744073709551615
export JSON_DEPTH_CEILING UInt := 100000
export MAX_DECODE_DEPTH := 2048
export STRING_MAX_LENGTH UInt := 2147483647
SH_VOID := 0
export SH_BOOL := 1
export SH_INT := 2
export SH_UINT := 3
export SH_FLOAT := 4
export SH_STRING := 5
export SH_BYTES := 6
export SH_LIST := 7
export SH_MAP := 8
export SH_SET := 9
export SH_OPTIONAL := 10
export SH_RECORD := 11
export SH_ALTERNATIVE := 12
export SH_BIGINT := 13
export SH_DECIMAL := 14
SH_OBJECT := 17
export SH_SHARED := 19
export SH_IP := 20
export SH_CIDR := 21
export SH_ARRAY := 22
export SH_FLAG_BOXED := 1
export SH_FLAG_NULLABLE := 2
SH_FLAG_BYTE_TAG := 2
export SH_FLAG_TEXT_FORM := 4
export SH_FLAG_JSON_FORM := 8
export SH_FLAG_JSON_TREE := 16
SH_FLAG_STR_NICHE := 16
export SH_FLAG_HEAP_PAYLOAD := 32
export SH_FLAG_NAME_ONLY := 64
export SH_MEMBER_DEFAULT := 1
SH_STR_NONE_TAG UInt64 := 9223372036854775808

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_read_u8(p ConstPtr[Void]) UInt8 {
	q ConstPtr[UInt8] := p
	return q.read()
}

// The address `off` bytes past `base`.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_at(base ConstPtr[Void], off UInt) Ptr[Void] {
	return ptr_byte_add(base, off.to_int_wrapping())
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_u32_raw(p ConstPtr[Void], off UInt) UInt32 {
	q ConstPtr[UInt32] := sh_at(p, off)
	return q.read()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_u32(p ConstPtr[Void], off UInt) UInt {
	return sh_u32_raw(p, off).to_uint64()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn sh_i32(p ConstPtr[Void], off UInt) Int {
	q ConstPtr[Int32] := sh_at(p, off)
	return q.read().to_int()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_cptr(p ConstPtr[Void], off UInt) ConstPtr[Void] {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	q ConstPtr[ConstPtr[Void]?] := sh_at(p, off)
	return q.read() or p
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_opt_cptr(p ConstPtr[Void], off UInt) ConstPtr[Void]? {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	q ConstPtr[ConstPtr[Void]?] := sh_at(p, off)
	return q.read()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn sh_img(table ConstPtr[Void]) ConstPtr[Void] {
	return sh_cptr(table, 0)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_shapes_base(table ConstPtr[Void]) ConstPtr[Void] {
	img := sh_img(table)
	return sh_at(img, sh_u32(img, 4)).as_const()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_members_base(table ConstPtr[Void]) ConstPtr[Void] {
	img := sh_img(table)
	return sh_at(img, sh_u32(img, 12)).as_const()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_strings_base(table ConstPtr[Void]) ConstPtr[Void] {
	img := sh_img(table)
	return sh_at(img, sh_u32(img, 20)).as_const()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_root(table ConstPtr[Void]) UInt {
	return sh_u32(sh_img(table), 28)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn sh_shape_ptr(table ConstPtr[Void], idx UInt) ConstPtr[Void] {
	img := sh_img(table)
	return sh_at(img, sh_u32(img, 4) + idx * 32)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn sh_member_ptr(table ConstPtr[Void], idx UInt) ConstPtr[Void] {
	img := sh_img(table)
	return sh_at(img, sh_u32(img, 12) + idx * 32)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_shape(table ConstPtr[Void], idx UInt, var out &List[UInt32]) Void {
	void memcpy(list_ptr(out), sh_shape_ptr(table, idx), 32)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_member(table ConstPtr[Void], idx UInt, var out &List[UInt32]) Void {
	void memcpy(list_ptr(out), sh_member_ptr(table, idx), 32)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_str_at(table ConstPtr[Void], name_off UInt) String {
	if name_off == 4294967295 { return "" }

	img := sh_img(table)
	cstr ConstPtr[CChar] := sh_at(img, sh_u32(img, 20) + name_off)
	return cstr.decode_utf8() or ""
}

export fn sh_resolve(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	idx UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot ConstPtr[Void]
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
) ConstPtr[Void] {
	flags := (sh_u32(sh_shape_ptr(table, idx), 0) >>> 8) & 255
	if (flags & 1) != 0 { return sh_cptr(slot, 0) }

	return slot
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_some(table ConstPtr[Void], idx UInt, val ConstPtr[Void]) ConstPtr[Void]? {
	sp := sh_shape_ptr(table, idx)
	flags := (sh_u32(sp, 0) >>> 8) & 255
	if (flags & 32) != 0 { return sh_opt_cptr(val, 0) }

	if (flags & 16) != 0 {
		lo := sh_read_u64(val, 8)
		hi := sh_read_u64(sh_at(val, 8).as_const(), 8)
		return if (lo | (hi ^ SH_STR_NONE_TAG)) != 0 { val } else { null }
	}

	if (flags & 2) != 0 {
		q ConstPtr[Int] := val
		return if q.read() != 0 { val } else { null }
	}

	if sh_read_u8(val) == 0 { return null }

	return ptr_byte_add(val, sh_i32(sp, 28))
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_active_case(table ConstPtr[Void], idx UInt, base ConstPtr[Void]) UInt {
	sp := sh_shape_ptr(table, idx)
	flags := (sh_u32(sp, 0) >>> 8) & 255
	first := sh_u32(sp, 12)
	cnt := sh_u32(sp, 16)
	tp := sh_at(base, sh_u32(sp, 28))
	tag := if (flags & 2) != 0 { sh_read_u8(tp).to_uint64() } else { sh_read_u64(tp, 8) }
	var k UInt = 0

	while k < cnt {
		if sh_u32(sh_member_ptr(table, first + k), 12) == tag { return first + k }

		k += 1
	}

	return first
}

fn align_up(n, a UInt) UInt {
	return ((n + a - 1) / a) * a
}

export fn sh_map_view(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	idx UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	val ConstPtr[Void],
	var out4 &List[UInt]
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
) ConstPtr[Void]? {
	sp := sh_shape_ptr(table, idx)
	kind := (sh_u32(sp, 0) & 255).to_int() or 0
	k_sp := sh_shape_ptr(table, sh_u32(sp, 20))
	k_sz := sh_u32(k_sp, 4)
	k_al := (sh_u32(k_sp, 0) >>> 16) & 65535
	var v_sz UInt = 0
	var v_al UInt = 1

	if kind == SH_MAP {
		v_sp := sh_shape_ptr(table, sh_u32(sp, 24))
		v_sz = sh_u32(v_sp, 4)
		v_al = (sh_u32(v_sp, 0) >>> 16) & 65535
	}

	var ka = k_al
	if ka < 8 { ka = 8 }

	key_off := align_up(8, ka)
	var va = v_al
	if va < 1 { va = 1 }

	val_off := align_up(key_off + k_sz, va)
	var sa = if ka > va { ka } else { va }
	if sa < 8 { sa = 8 }
	out4[0] = sh_read_u64(sh_at(val, 24), 8)
	out4[1] = align_up(val_off + v_sz, sa)
	out4[2] = key_off
	out4[3] = val_off
	return sh_opt_cptr(val, 0)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_read_i64(p ConstPtr[Void], size UInt) Int {
	return match size.to_int_wrapping() {
		1 => {
			q ConstPtr[Int8] := p
			q.read().to_int()
		}
		2 => {
			q ConstPtr[Int16] := p
			q.read().to_int()
		}
		4 => {
			q ConstPtr[Int32] := p
			q.read().to_int()
		}
		_ => {
			q ConstPtr[Int] := p
			q.read()
		}
	}
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_read_u64(p ConstPtr[Void], size UInt) UInt64 {
	return match size.to_int_wrapping() {
		1 => {
			q ConstPtr[UInt8] := p
			q.read().to_uint64()
		}
		2 => {
			q ConstPtr[UInt16] := p
			q.read().to_uint64()
		}
		4 => {
			q ConstPtr[UInt32] := p
			q.read().to_uint64()
		}
		_ => {
			q ConstPtr[UInt64] := p
			q.read()
		}
	}
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_read_f32(p ConstPtr[Void]) Float32 {
	q ConstPtr[Float32] := p
	return q.read()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_read_f64(p ConstPtr[Void]) Float {
	q ConstPtr[Float] := p
	return q.read()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_map_live(entry ConstPtr[Void]) Bool {
	q ConstPtr[Int] := entry
	return q.read() < 0
}

fn sh_set_u8(dst Ptr[UInt8], v UInt8) Void {
	var x = v
	void memcpy(dst, const_pointer_to(x), 1)
}

// Fields of a C request struct (see `JsonWriteReq` in shape.c): every field is one
// 8-byte slot, so an offset is `8 * index`.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_i64(p ConstPtr[Void], off Int) Int {
	return sh_read_i64(ptr_byte_add(p, off), 8)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_flag(p ConstPtr[Void], off Int) Bool {
	return sh_i64(p, off) != 0
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_cptr_field(p ConstPtr[Void], off Int) ConstPtr[Void] {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	q ConstPtr[ConstPtr[Void]?] := ptr_byte_add(p, off).as_const()
	return q.read() or p
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_ptr_field(p ConstPtr[Void], off Int) Ptr[Void] {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	q ConstPtr[Ptr[Void]?] := ptr_byte_add(p, off).as_const()
	return q.read() or ptr_byte_add(p, off)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_opt_ptr_field(p ConstPtr[Void], off Int) Ptr[Void]? {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	q ConstPtr[Ptr[Void]?] := ptr_byte_add(p, off).as_const()
	return q.read()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_store_u8(p ConstPtr[Void], off Int, v UInt8) Void {
	dst := sh_opt_ptr_field(p, off)
	if dst == null { return }

	q Ptr[UInt8] := dst
	sh_set_u8(q, v)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_store_str(p ConstPtr[Void], off Int, s &String) Void {
	dst := sh_opt_ptr_field(p, off)
	if dst != null { msstd_sh_set_str(dst, s) }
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
	match sz.to_int_wrapping() {
		1 => jr_write_u8(slot, v.to_uint8_wrapping())
		2 => {
			var n = (v & 65535).to_uint16_wrapping()
			void memcpy(slot, const_pointer_to(n), 2)
		}
		4 => {
			var n = (v & 4294967295).to_uint32_wrapping()
			void memcpy(slot, const_pointer_to(n), 4)
		}
		_ => jr_write_i64(slot, v)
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

// True when a shape is the untyped JsonValue alternative.
export fn sh_is_json_tree(kind, flags Int) Bool {
	return kind == SH_ALTERNATIVE and (flags & SH_FLAG_JSON_TREE) != 0
}

// Writes the none representation for an optional slot when it is not all-zero.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_write_none(flags Int, slot Ptr[Void]) Bool {
	if (flags & SH_FLAG_STR_NICHE) != 0 {
		jr_write_u64(slot, 0)
		jr_write_u64(sh_at(slot.as_const(), 8), SH_STR_NONE_TAG)
	}

	return true
}

// Initializes an absent record/variant field if optional or void; returns false if
// required.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_absent_ok(kind, flags Int, slot Ptr[Void]) Bool {
	if kind == SH_OPTIONAL { return jr_write_none(flags, slot) }
	return kind == SH_VOID
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_shared_finish(slot, cell Ptr[Void], ok Bool) Bool {
	if not ok {
		msrt_shared_free_shell(cell)
		return false
	}

	jr_write_ptr(slot, cell)
	return true
}

NO_NAME UInt := 4294967295
KIND_TYPE_NAMES List[String] := [
	"value", "Bool", "Int", "UInt", "Float", "String", "Bytes", "List", "Map", "Set"
]

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_type_name(table ConstPtr[Void], kind Int, name UInt) String {
	if name != NO_NAME { return sh_str_at(table, name) }

	at := kind.to_uint64_wrapping()
	if kind < 0 or at >= KIND_TYPE_NAMES.length() { return "value" }

	return KIND_TYPE_NAMES[at].clone()
}

// One shape-table entry unpacked into plain fields.
export type Shape {
	idx, size, name, first, count, elem, value UInt
	kind, flags Int
	extra UInt32
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn sh_load(shapes ConstPtr[Void], idx UInt) Shape {
	sp := sh_at(shapes, idx * 32).as_const()
	w0 := sh_u32_raw(sp, 0).to_int()
	return Shape(
		idx: idx, kind: w0 & 255, flags: (w0 >>> 8) & 255, size: sh_u32(sp, 4),
		name: sh_u32(sp, 8), first: sh_u32(sp, 12), count: sh_u32(sp, 16),
		elem: sh_u32(sp, 20), value: sh_u32(sp, 24), extra: sh_u32_raw(sp, 28)
	)
}

fn jr_decode_ip(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	members ConstPtr[Void],
	sp &Shape,
	text &String,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void]
) Bool {
	if sp.count != 3 { return false }

	parsed := ip_parse(text.view_bytes())
	if parsed == null { return false }

	norm := ip_normalize(parsed)
	words := ip_pack_u64(norm.bytes)
	m0 := sh_u32(sh_at(members, sp.first * 32).as_const(), 8)
	m1 := sh_u32(sh_at(members, (sp.first + 1) * 32).as_const(), 8)
	m2 := sh_u32(sh_at(members, (sp.first + 2) * 32).as_const(), 8)
	jr_write_u8(sh_at(slot.as_const(), m0), if norm.v6 { 1 } else { 0 })
	jr_write_u64(sh_at(slot.as_const(), m1), words.hi)
	jr_write_u64(sh_at(slot.as_const(), m2), words.lo)
	return true
}

fn jr_decode_cidr(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	members ConstPtr[Void],
	sp &Shape,
	text &String,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void]
) Bool {
	if sp.count != 4 { return false }

	parsed := cidr_parse(text.view_bytes())
	if parsed == null { return false }

	words := ip_pack_u64(parsed.addr.bytes)
	m0 := sh_u32(sh_at(members, sp.first * 32).as_const(), 8)
	m1 := sh_u32(sh_at(members, (sp.first + 1) * 32).as_const(), 8)
	m2 := sh_u32(sh_at(members, (sp.first + 2) * 32).as_const(), 8)
	m3 := sh_u32(sh_at(members, (sp.first + 3) * 32).as_const(), 8)
	jr_write_u8(sh_at(slot.as_const(), m0), if parsed.addr.v6 { 1 } else { 0 })
	jr_write_u8(sh_at(slot.as_const(), m1), parsed.bits.to_uint8_wrapping())
	jr_write_u64(sh_at(slot.as_const(), m2), words.hi)
	jr_write_u64(sh_at(slot.as_const(), m3), words.lo)
	return true
}

export fn jr_decode_net(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	members ConstPtr[Void],
	sp &Shape,
	text &String,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void]
) Bool {
	if sp.kind == SH_IP { return jr_decode_ip(members, sp, text, slot) }
	return jr_decode_cidr(members, sp, text, slot)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_decode_num(kind Int, text &String, slot Ptr[Void]) Bool {
	if kind == SH_DECIMAL { return msstd_decimal_parse_slot(text, slot) }

	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	var big Ptr[Void]? = null

	if msstd_bigint_parse_dec(text, pointer_to(big)) == 0 {
		b := big

		if b != null {
			jr_write_ptr(slot, b)
			return true
		}
	}

	return false
}

// Whether `v` fits an integer `size` bytes wide (unsigned when `kind` is `SH_UINT`).
export fn jr_int_fits(kind Int, size UInt, v Int) Bool {
	if size >= 8 { return true }

	bits := (size * 8).to_int() or 64
	if kind == SH_UINT { return v >= 0 and v < (1 << bits) }

	half := 1 << (bits - 1)
	return v >= -half and v < half
}

// Parses `text` (already validated by `valid_float_text`) as a finite 32- or 64-bit
// float and writes it into `slot`.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn jr_write_float(size UInt, text &String, slot Ptr[Void]) Bool {
	if size == 4 {
		fv := ms_os_parse_f32(text)
		if not fv.is_finite() { return false }

		var x = fv
		void memcpy(slot, const_pointer_to(x), 4)
		return true
	}

	dv := text.parse_float()
	if dv == null or not dv.is_finite() { return false }

	var x = dv
	void memcpy(slot, const_pointer_to(x), 8)
	return true
}
