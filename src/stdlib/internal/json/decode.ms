// ms: allow_effect ffi

import (
	ConstPtr, Ptr, c_fn, const_pointer_to, pointer_to from "@std/c.ms",
	base64_decode from "@std/data/encoding.ms",

	* as data_abi from "@std/internal/abi/data.ms",
	msstd_json_read_ready, msstd_json_read_register, msstd_sh_read_str,
	msstd_sh_set_err from "@std/internal/abi/data.ms",
	ms_os_parse_f32, ms_os_parse_f64 from "@std/internal/abi/process.ms",
	MS_STATUS_FAILED, MS_STATUS_INVALID_DATA, MS_STATUS_INVALID_INPUT,
	MS_STATUS_LIMIT_EXCEEDED, MS_STATUS_OK from "@std/internal/abi/status.ms",
	to_u8 from "@std/internal/c/int.ms",
	memcpy, ms_free from "@std/internal/c/memory.ms",
	JsonDoc, doc_child, doc_key, empty_doc,
	scan_into_doc from "@std/internal/json/doc.ms",
	* as jffi from "@std/internal/json/ffi.ms",
	JSON_DEPTH_CEILING, STRING_MAX_LENGTH, jr_desc_valid, jr_zero, sh_cptr, sh_i64,
	sh_opt_ptr_field, sh_ptr_field from "@std/internal/json/ffi.ms",
	parse_i64_span, parse_u64_span, valid_float_text from "@std/internal/json/lex.ms",
	* as jshape from "@std/internal/json/shape.ms",
	sh_root, sh_shape from "@std/internal/json/shape.ms",
	build_tree, expect_kind, format_mismatch,
	mismatch from "@std/internal/json/tree.ms",
	member_offset from "@std/internal/json/write.ms",
	I64_MAX from "@std/internal/runtime/errors.ms",
)

// Decodes a parsed `JsonDoc` into a typed value laid out by a shape table.

// The decoder's state: the document, the shape table, and two reusable word buffers
// that `sh_shape` and `sh_member` fill from the table.
export type Dec {
	doc JsonDoc
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void]
	strict Bool
	sh, mem List[UInt32]
}

// One shape-table entry unpacked into plain fields.
type Shape {
	idx, size, name, first, count, elem, value UInt
	kind, flags Int
	extra UInt32
}

// A run of `cnt` members starting at `first`, decoded from object node `id` into
// `base`.
type Fields {
	first, cnt, id UInt
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	base Ptr[Void]
}

type AltPick {
	pay UInt
	has_pay Bool
	idx UInt?
}

type MapCtx {
	key Shape
	name, v_idx, vsz, id UInt
	depth Int
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot, k_sl, v_sl Ptr[Void]
}

TREE_NONE := 0
TREE_OK := 1
TREE_FAIL := 2
NO_NAME UInt := 4294967295

fn load_shape(var dc &Dec, idx UInt) Shape {
	jshape.sh_shape(dc.table, idx, dc.sh)

	w0 := dc.sh[0].to_int()
	return Shape(
		idx: idx, kind: w0 & 255, flags: (w0 >>> 8) & 255, size: dc.sh[1].to_uint64(),
		name: dc.sh[2].to_uint64(), first: dc.sh[3].to_uint64(),
		count: dc.sh[4].to_uint64(), elem: dc.sh[5].to_uint64(),
		value: dc.sh[6].to_uint64(), extra: dc.sh[7]
	)
}

fn kind_type_name(kind Int) String {
	if kind == jshape.SH_BOOL { return "Bool" }
	if kind == jshape.SH_INT { return "Int" }
	if kind == jshape.SH_UINT { return "UInt" }
	if kind == jshape.SH_FLOAT { return "Float" }
	if kind == jshape.SH_STRING { return "String" }
	if kind == jshape.SH_BYTES { return "Bytes" }
	if kind == jshape.SH_LIST { return "List" }
	if kind == jshape.SH_MAP { return "Map" }
	if kind == jshape.SH_SET { return "Set" }

	return "value"
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn type_name(table ConstPtr[Void], kind Int, name UInt) String {
	if name != NO_NAME { return jshape.sh_str_at(table, name) }
	return kind_type_name(kind)
}

fn misfit(var dc &Dec, sp &Shape, id UInt) Bool {
	return mismatch(dc.doc, id, jffi.WHY_TYPE, type_name(dc.table, sp.kind, sp.name))
}

fn find_member(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	first,
	cnt UInt,
	name &String,
	var mem_buf &List[UInt32]
) UInt? {
	var i UInt = 0

	while i < cnt {
		jshape.sh_member(table, first + i, mem_buf)
		if jshape.sh_str_at(table, mem_buf[0].to_uint64()) == name { return i }

		i += 1
	}

	return null
}

// The index of the member of object node `id` named `name`, or null.
fn find_key(d &JsonDoc, id UInt, name &String) UInt? {
	nd := d.nodes[id]
	var j UInt = 0

	while j < nd.count {
		if d.members[nd.first + j].key == name { return j }

		j += 1
	}

	return null
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_bool(var dc &Dec, id UInt, slot Ptr[Void]) Bool {
	if not expect_kind(dc.doc, id, jffi.KIND_BOOL) { return false }

	jffi.jr_write_u8(slot, if dc.doc.nodes[id].first != 0 { 1 } else { 0 })
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_u64(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void]) Bool {
	text := dc.doc.nodes[id].text
	if text.starts_with("-") { return misfit(dc, sp, id) }

	ur := parse_u64_span(text)
	if ur == null { return misfit(dc, sp, id) }

	jffi.jr_write_u64(slot, ur.mag)
	return true
}

// Whether `v` fits an integer `size` bytes wide that is unsigned when `kind` is
// `SH_UINT`.
fn int_fits(kind Int, size UInt, v Int) Bool {
	if size >= 8 { return true }

	bits := (size * 8).to_int() or 64
	if kind == jshape.SH_UINT { return v >= 0 and v < (1 << bits) }

	half := 1 << (bits - 1)
	return v >= -half and v < half
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_int(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void]) Bool {
	if not expect_kind(dc.doc, id, jffi.KIND_NUMBER) { return false }
	if sp.kind == jshape.SH_UINT and sp.size == 8 {
		return decode_u64(dc, sp, id, slot)
	}

	ir := parse_i64_span(dc.doc.nodes[id].text)
	if ir == null or not int_fits(sp.kind, sp.size, ir) { return misfit(dc, sp, id) }

	jffi.jr_write_int(slot, sp.size, ir)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_float(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void]) Bool {
	if not expect_kind(dc.doc, id, jffi.KIND_NUMBER) { return false }

	text := dc.doc.nodes[id].text
	if not valid_float_text(text) { return misfit(dc, sp, id) }

	if sp.size == 4 {
		fv := ms_os_parse_f32(text)
		if not fv.is_finite() { return misfit(dc, sp, id) }

		var x = fv
		void memcpy(slot, const_pointer_to(x), 4)
		return true
	}

	dv := ms_os_parse_f64(text)
	if not dv.is_finite() { return misfit(dc, sp, id) }

	var x = dv
	void memcpy(slot, const_pointer_to(x), 8)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_string(var dc &Dec, id UInt, slot Ptr[Void]) Bool {
	if not expect_kind(dc.doc, id, jffi.KIND_STRING) { return false }

	data_abi.msstd_sh_set_str(slot, dc.doc.nodes[id].text)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_bytes(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void]) Bool {
	if not expect_kind(dc.doc, id, jffi.KIND_STRING) { return false }

	dec := base64_decode(dc.doc.nodes[id].text)

	if bs := dec {
		data_abi.msstd_sh_set_bytes(slot, bs)
		return true
	} else {
		return misfit(dc, sp, id)
	}
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_scalar(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void]) Bool {
	if sp.kind == jshape.SH_BOOL { return decode_bool(dc, id, slot) }
	if sp.kind == jshape.SH_INT or sp.kind == jshape.SH_UINT {
		return decode_int(dc, sp, id, slot)
	}
	if sp.kind == jshape.SH_FLOAT { return decode_float(dc, sp, id, slot) }
	if sp.kind == jshape.SH_STRING { return decode_string(dc, id, slot) }
	if sp.kind == jshape.SH_BYTES { return decode_bytes(dc, sp, id, slot) }

	return misfit(dc, sp, id)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_list(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void], depth Int) Bool {
	if not expect_kind(dc.doc, id, jffi.KIND_ARRAY) { return false }

	cnt := dc.doc.nodes[id].count
	var el_sz UInt = 0
	data_abi.msstd_jr_list_op(0, slot, dc.table, sp.elem, cnt, pointer_to(el_sz))

	var i UInt = 0

	while i < cnt {
		item := jffi.jr_ptr_field(slot, el_sz, i)
		jffi.jr_zero(item, el_sz)

		if not decode_with(dc, sp.elem, doc_child(dc.doc, id, i), item, depth + 1) {
			data_abi.msstd_jr_list_op(1, slot, dc.table, sp.elem, 0, pointer_to(el_sz))
			return false
		}

		jffi.jr_list_set_len(slot, i + 1)
		i += 1
	}

	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_set(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void], depth Int) Bool {
	if not expect_kind(dc.doc, id, jffi.KIND_ARRAY) { return false }

	cnt := dc.doc.nodes[id].count
	k_sz := load_shape(dc, sp.elem).size
	void data_abi.msstd_jr_map_op(
		0, slot, dc.table, sp.elem, jffi.NO_SHAPE, cnt, null, null
	)

	item := jffi.jr_alloc(k_sz)
	var i UInt = 0

	while i < cnt {
		jffi.jr_zero(item, k_sz)

		if not decode_with(dc, sp.elem, doc_child(dc.doc, id, i), item, depth + 1) {
			void data_abi.msstd_jr_map_op(
				2, slot, dc.table, sp.elem, jffi.NO_SHAPE, 0, null, null
			)
			ms_free(item)
			return false
		}

		void data_abi.msstd_jr_map_op(
			1, slot, dc.table, sp.elem, jffi.NO_SHAPE, 0, item, item
		)
		i += 1
	}

	ms_free(item)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn fill_bool_key(k_sl Ptr[Void], kn &String) Bool {
	if kn != "true" and kn != "false" { return false }

	jffi.jr_write_u8(k_sl, if kn == "true" { 1 } else { 0 })
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn fill_int_key(key &Shape, k_sl Ptr[Void], kn &String) Bool {
	ir := parse_i64_span(kn)
	if ir == null { return false }

	jffi.jr_write_int(k_sl, key.size, ir)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn fill_alt_key(var dc &Dec, key &Shape, k_sl Ptr[Void], kn &String) Bool {
	idx := find_member(dc.table, key.first, key.count, kn, dc.mem)
	if idx == null { return false }

	jshape.sh_member(dc.table, key.first + idx, dc.mem)
	if dc.mem[5].to_int() != 0 { return false }

	jffi.jr_write_alt_tag(k_sl, key.flags, key.extra.to_uint64(), dc.mem[3])
	return true
}

// Writes the map key named `kn` into the key slot; false when `kn` is not a valid key.
fn fill_key(var dc &Dec, mc &MapCtx, kn &String) Bool {
	kind := mc.key.kind

	if kind == jshape.SH_STRING {
		data_abi.msstd_sh_set_str(mc.k_sl, kn)
		return true
	}

	if kind == jshape.SH_INT { return fill_int_key(mc.key, mc.k_sl, kn) }
	if kind == jshape.SH_BOOL { return fill_bool_key(mc.k_sl, kn) }
	if kind == jshape.SH_ALTERNATIVE { return fill_alt_key(dc, mc.key, mc.k_sl, kn) }

	return false
}

fn map_misfit(var dc &Dec, mc &MapCtx) Bool {
	return mismatch(
		dc.doc, mc.id, jffi.WHY_TYPE, type_name(dc.table, jshape.SH_MAP, mc.name)
	)
}

fn map_entry(var dc &Dec, mc &MapCtx, i UInt) Bool {
	kn := doc_key(dc.doc, mc.id, i)
	jffi.jr_zero(mc.k_sl, mc.key.size)
	if not fill_key(dc, mc, kn) { return map_misfit(dc, mc) }

	jffi.jr_zero(mc.v_sl, mc.vsz)

	cid := doc_child(dc.doc, mc.id, i)

	if not decode_with(dc, mc.v_idx, cid, mc.v_sl, mc.depth + 1) {
		data_abi.msstd_jr_drop_slot(dc.table, mc.key.idx, mc.k_sl)
		return false
	}

	added := data_abi.msstd_jr_map_op(
		1, mc.slot, dc.table, mc.key.idx, mc.v_idx, 0, mc.k_sl, mc.v_sl
	)
	if added == 0 { return map_misfit(dc, mc) }

	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_map(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void], depth Int) Bool {
	if not expect_kind(dc.doc, id, jffi.KIND_OBJECT) { return false }

	key := load_shape(dc, sp.elem)
	v_sz := load_shape(dc, sp.value).size
	cnt := dc.doc.nodes[id].count
	void data_abi.msstd_jr_map_op(0, slot, dc.table, sp.elem, sp.value, cnt, null, null)

	k_sl := jffi.jr_alloc(key.size)
	v_sl := jffi.jr_alloc(v_sz)
	mc := MapCtx(
		key: key, name: sp.name, v_idx: sp.value, vsz: v_sz, id: id, depth: depth,
		slot: slot, k_sl: k_sl, v_sl: v_sl
	)
	var ok = true
	var i UInt = 0

	while i < cnt and ok {
		ok = map_entry(dc, mc, i)
		i += 1
	}

	ms_free(k_sl)
	ms_free(v_sl)
	if ok { return true }

	void data_abi.msstd_jr_map_op(2, slot, dc.table, sp.elem, sp.value, 0, null, null)
	return false
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_container(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void], depth Int) Bool {
	if sp.kind == jshape.SH_LIST { return decode_list(dc, sp, id, slot, depth) }
	if sp.kind == jshape.SH_SET { return decode_set(dc, sp, id, slot, depth) }

	return decode_map(dc, sp, id, slot, depth)
}

fn decode_heap_optional(
	var dc &Dec,
	sp &Shape,
	id UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void],
	depth Int
) Bool {
	blk := jffi.jr_alloc(load_shape(dc, sp.elem).size)

	if not decode_with(dc, sp.elem, id, blk, depth + 1) {
		ms_free(blk)
		return false
	}

	jffi.jr_write_ptr(slot, blk)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_optional(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void], depth Int) Bool {
	if dc.doc.nodes[id].kind == jffi.KIND_NULL { return true }
	if (sp.flags & jffi.SH_FLAG_HEAP_PAYLOAD) != 0 {
		return decode_heap_optional(dc, sp, id, slot, depth)
	}

	nullable := (sp.flags & jffi.SH_FLAG_NULLABLE) != 0
	off := if nullable { 0 } else { member_offset(sp.extra) }
	target := if off == 0 { slot } else { data_abi.msstd_sh_add(slot.as_const(), off) }
	if not decode_with(dc, sp.elem, id, target, depth + 1) { return false }

	if not nullable { jffi.jr_write_u8(slot, 1) }
	return true
}

fn check_unknown_fields(var dc &Dec, fl &Fields) Bool {
	obj_cnt := dc.doc.nodes[fl.id].count
	var i UInt = 0

	while i < obj_cnt {
		name := doc_key(dc.doc, fl.id, i)
		if find_member(dc.table, fl.first, fl.cnt, name, dc.mem) == null {
			return mismatch(dc.doc, fl.id, jffi.WHY_UNKNOWN, "")
		}

		i += 1
	}

	return true
}

// Drops the first `upto` fields of `fl` that were already decoded.
fn drop_fields(var dc &Dec, fl &Fields, upto UInt) Void {
	var done UInt = 0

	while done < upto {
		jshape.sh_member(dc.table, fl.first + done, dc.mem)

		e_shape := dc.mem[1].to_uint64()
		e_off := member_offset(dc.mem[2])
		data_abi.msstd_jr_drop_slot(
			dc.table, e_shape, data_abi.msstd_sh_add(fl.base.as_const(), e_off)
		)
		done += 1
	}
}

fn decode_field(var dc &Dec, fl &Fields, i UInt, depth Int) Bool {
	jshape.sh_member(dc.table, fl.first + i, dc.mem)

	f_shape := dc.mem[1].to_uint64()
	f_off := member_offset(dc.mem[2])
	f_flags := dc.mem[6].to_int()
	fname := jshape.sh_str_at(dc.table, dc.mem[0].to_uint64())
	slot := data_abi.msstd_sh_add(fl.base.as_const(), f_off)
	found := find_key(dc.doc, fl.id, fname)

	if found != null {
		child := doc_child(dc.doc, fl.id, found)
		return decode_with(dc, f_shape, child, slot, depth + 1)
	}

	has_default := (f_flags & jffi.SH_MEMBER_DEFAULT) != 0
	if (
		has_default
		and data_abi.msstd_jr_run_default(
			dc.table, fl.first + i, slot, fl.base.as_const()
		) != 0
	) {
		return true
	}

	fs_kind := load_shape(dc, f_shape).kind
	if fs_kind == jshape.SH_OPTIONAL or fs_kind == jshape.SH_VOID { return true }

	return mismatch(dc.doc, fl.id, jffi.WHY_MISSING, fname)
}

fn decode_fields(var dc &Dec, fl &Fields, depth Int) Bool {
	var i UInt = 0

	while i < fl.cnt {
		if not decode_field(dc, fl, i, depth) {
			drop_fields(dc, fl, i)
			return false
		}

		i += 1
	}

	return true
}

fn decode_fields_checked(var dc &Dec, fl &Fields, depth Int) Bool {
	if dc.strict and not check_unknown_fields(dc, fl) { return false }
	return decode_fields(dc, fl, depth)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_record(var dc &Dec, sp &Shape, id UInt, base Ptr[Void], depth Int) Bool {
	if not expect_kind(dc.doc, id, jffi.KIND_OBJECT) { return false }

	fl := Fields(first: sp.first, cnt: sp.count, id: id, base: base)
	return decode_fields_checked(dc, fl, depth)
}

// Finds the variant named by node `id`: a bare string, or an object with one key.
fn pick_variant(var dc &Dec, sp &Shape, id UInt) AltPick {
	nd := dc.doc.nodes[id]

	if nd.kind == jffi.KIND_STRING {
		idx := find_member(dc.table, sp.first, sp.count, nd.text, dc.mem)
		return AltPick(idx: idx, pay: 0, has_pay: false)
	}

	if nd.kind != jffi.KIND_OBJECT or nd.count != 1 {
		return AltPick(idx: null, pay: 0, has_pay: false)
	}

	idx := find_member(dc.table, sp.first, sp.count, doc_key(dc.doc, id, 0), dc.mem)
	return AltPick(idx: idx, pay: doc_child(dc.doc, id, 0), has_pay: true)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_alt(var dc &Dec, sp &Shape, id UInt, base Ptr[Void], depth Int) Bool {
	pk := pick_variant(dc, sp, id)
	pidx := pk.idx
	if pidx == null { return mismatch(dc.doc, id, jffi.WHY_VARIANT, "") }

	jshape.sh_member(dc.table, sp.first + pidx, dc.mem)

	wh_tag := dc.mem[3]
	wh_first := dc.mem[4].to_uint64()
	wh_count := dc.mem[5].to_uint64()
	if (wh_count == 0) == pk.has_pay { return misfit(dc, sp, id) }

	if pk.has_pay {
		if not expect_kind(dc.doc, pk.pay, jffi.KIND_OBJECT) { return false }

		fl := Fields(first: wh_first, cnt: wh_count, id: pk.pay, base: base)
		if not decode_fields_checked(dc, fl, depth) { return false }
	}

	jffi.jr_write_alt_tag(base, sp.flags, sp.extra.to_uint64(), wh_tag)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_aggregate(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void], depth Int) Bool {
	boxed := (sp.flags & jffi.SH_FLAG_BOXED) != 0
	base := if boxed { jffi.jr_alloc(sp.value) } else { slot }
	ok := if sp.kind == jshape.SH_RECORD {
		decode_record(dc, sp, id, base, depth)
	} else {
		decode_alt(dc, sp, id, base, depth)
	}
	if not boxed { return ok }

	if not ok {
		ms_free(base)
		return false
	}

	jffi.jr_write_ptr(slot, base)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_sum(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void], depth Int) Bool {
	if sp.kind == jshape.SH_OPTIONAL { return decode_optional(dc, sp, id, slot, depth) }
	return decode_aggregate(dc, sp, id, slot, depth)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_decimal(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void]) Bool {
	if not expect_kind(dc.doc, id, jffi.KIND_NUMBER) { return false }
	if data_abi.msstd_decimal_parse_slot(dc.doc.nodes[id].text, slot) == 0 {
		return true
	}

	return misfit(dc, sp, id)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_bigint(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void]) Bool {
	if not expect_kind(dc.doc, id, jffi.KIND_NUMBER) { return false }

	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	var big Ptr[Void]? = null

	if data_abi.msstd_bigint_parse_dec(dc.doc.nodes[id].text, pointer_to(big)) == 0 {
		b := big

		if b != null {
			jffi.jr_write_ptr(slot, b)
			return true
		}
	}

	return misfit(dc, sp, id)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_object(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void]) Bool {
	nd := dc.doc.nodes[id]
	res := data_abi.msstd_jr_parse_object(
		dc.table, sp.idx, if nd.kind == jffi.KIND_STRING { 1 } else { 0 }, nd.text, slot
	)
	if res == 1 { return true }
	if res == -2 { return expect_kind(dc.doc, id, jffi.KIND_STRING) }

	return misfit(dc, sp, id)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_ext(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void]) Bool {
	if sp.kind == jshape.SH_DECIMAL { return decode_decimal(dc, sp, id, slot) }
	if sp.kind == jshape.SH_BIGINT { return decode_bigint(dc, sp, id, slot) }
	if sp.kind == jshape.SH_OBJECT { return decode_object(dc, sp, id, slot) }

	return misfit(dc, sp, id)
}

// Decodes through the type's JSON tree constructor when the shape has one: `TREE_NONE`
// when it has none, else `TREE_OK` or `TREE_FAIL`.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_tree(var dc &Dec, sp &Shape, id UInt, slot Ptr[Void]) Int {
	if (sp.flags & jshape.SH_FLAG_JSON_TREE) == 0 { return TREE_NONE }

	hooks := jshape.sh_opt_cptr(dc.table, 8)
	if hooks == null { return TREE_NONE }

	hk := data_abi.msstd_sh_add(hooks, (sp.idx * 40).to_int() or 0).as_const()
	desc := jshape.sh_opt_cptr(hk, 0)
	ctor := jshape.sh_opt_cptr(hk, 32)
	if desc == null or ctor == null { return TREE_NONE }
	if not jffi.jr_desc_valid(desc) { return TREE_FAIL }
	if not build_tree(dc.doc, id, desc, ctor, slot) { return TREE_FAIL }

	return TREE_OK
}

// Decodes node `id` into `slot` as shape `idx`; on failure `dc.doc` records where.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
export fn decode_with(var dc &Dec, idx, id UInt, slot Ptr[Void], depth Int) Bool {
	sp := load_shape(dc, idx)
	if depth >= jffi.MAX_DECODE_DEPTH { return misfit(dc, sp, id) }

	tr := decode_tree(dc, sp, id, slot)
	if tr == TREE_FAIL { return misfit(dc, sp, id) }
	if tr == TREE_OK { return true }
	if sp.kind <= jshape.SH_BYTES { return decode_scalar(dc, sp, id, slot) }
	if sp.kind <= jshape.SH_SET { return decode_container(dc, sp, id, slot, depth) }
	if sp.kind <= jshape.SH_ALTERNATIVE { return decode_sum(dc, sp, id, slot, depth) }

	return decode_ext(dc, sp, id, slot)
}

type LimitsResult {
	status Int
	max_depth, max_values UInt
}

// The optional input-size, nesting and value-count bounds a caller passed.
type Bounds {
	max_b, max_d, max_v Int?
}

fn is_negative(bound Int?) Bool {
	return bound != null and bound < 0
}

// The bound as a count; the caller has already rejected a negative one.
fn count_of(bound Int?) UInt? {
	if bound == null { return null }
	return bound.to_uint64_wrapping()
}

fn check_limits(len UInt, b &Bounds) LimitsResult {
	if is_negative(b.max_b) or is_negative(b.max_d) or is_negative(b.max_v) {
		return LimitsResult(
			status: MS_STATUS_INVALID_INPUT, max_depth: 0, max_values: 0
		)
	}

	max_b := count_of(b.max_b)
	if len > STRING_MAX_LENGTH or (max_b != null and len > max_b) {
		return LimitsResult(
			status: MS_STATUS_LIMIT_EXCEEDED, max_depth: 0, max_values: 0
		)
	}

	max_d := count_of(b.max_d) or JSON_DEPTH_CEILING
	lim_d := if max_d < JSON_DEPTH_CEILING { max_d } else { JSON_DEPTH_CEILING }
	lim_v := count_of(b.max_v) or I64_MAX
	return LimitsResult(status: MS_STATUS_OK, max_depth: lim_d, max_values: lim_v)
}

// The fields of the C `JsonReadReq` (shape.c), 8 bytes apiece: the text, the three
// optional bounds, then the typed-decode or tree-build inputs and the outputs.
READ_TEXT := 0
READ_TABLE := 56
READ_DESC := 64
READ_CTOR := 72
READ_IGNORE_UNKNOWN := 80
READ_OUT := 88
READ_ERR := 96

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn optional_bound(req ConstPtr[Void], flag_at Int) Int? {
	if sh_i64(req, flag_at) == 0 { return null }
	return sh_i64(req, flag_at + 8)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn read_bounds(req ConstPtr[Void]) Bounds {
	return Bounds(
		max_b: optional_bound(req, 8), max_d: optional_bound(req, 24),
		max_v: optional_bound(req, 40)
	)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn cb_parse_tree(req ConstPtr[Void]) UInt8 {
	text := msstd_sh_read_str(sh_cptr(req, READ_TEXT))
	desc := sh_cptr(req, READ_DESC)
	lim := check_limits(text.length(), read_bounds(req))
	if lim.status != MS_STATUS_OK { return to_u8(lim.status) }
	if not jr_desc_valid(desc) { return to_u8(MS_STATUS_FAILED) }

	var doc = empty_doc()
	st := scan_into_doc(
		text, lim.max_depth, lim.max_values, doc, sh_opt_ptr_field(req, READ_ERR)
	)
	if st != MS_STATUS_OK { return to_u8(st) }
	if doc.nodes.is_empty() { return to_u8(MS_STATUS_FAILED) }

	out := sh_ptr_field(req, READ_OUT)
	if build_tree(doc, doc.root, desc, sh_cptr(req, READ_CTOR), out) {
		return to_u8(MS_STATUS_OK)
	}

	return to_u8(MS_STATUS_FAILED)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn cb_decode(req ConstPtr[Void]) UInt8 {
	table := sh_cptr(req, READ_TABLE)
	text := msstd_sh_read_str(sh_cptr(req, READ_TEXT))
	lim := check_limits(text.length(), read_bounds(req))
	if lim.status != MS_STATUS_OK { return to_u8(lim.status) }

	err := sh_opt_ptr_field(req, READ_ERR)
	var doc = empty_doc()
	st := scan_into_doc(text, lim.max_depth, lim.max_values, doc, err)
	if st != MS_STATUS_OK { return to_u8(st) }

	var dc = Dec(
		doc: doc, table: table, strict: sh_i64(req, READ_IGNORE_UNKNOWN) == 0,
		sh: [0, 0, 0, 0, 0, 0, 0, 0], mem: [0, 0, 0, 0, 0, 0, 0, 0]
	)
	root := sh_root(table)
	sh_shape(table, root, dc.sh)

	out := sh_ptr_field(req, READ_OUT)
	jr_zero(out, dc.sh[1].to_uint64())
	if decode_with(dc, root, dc.doc.root, out, 0) { return to_u8(MS_STATUS_OK) }

	if err != null { msstd_sh_set_err(err, format_mismatch(dc.doc)) }
	return to_u8(MS_STATUS_INVALID_DATA)
}

export fn json_read_register() Void {
	if msstd_json_read_ready() != 0 { return }

	msstd_json_read_register(c_fn(cb_parse_tree), c_fn(cb_decode))
}
