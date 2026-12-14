// ms: allow_effect ffi

import (
	ConstPtr, Ptr, c_fn, const_pointer_to, pointer_to from "@std/c.ms",
	base64_decode from "@std/data/encoding.ms",
	JsonValue from "@std/data/json.ms",

	* as data_abi from "@std/internal/abi/data.ms",
	msstd_json_read_register, msstd_sh_read_str,
	msstd_sh_set_err from "@std/internal/abi/data.ms",
	ms_os_parse_f32, ms_os_parse_f64 from "@std/internal/abi/process.ms",
	MS_STATUS_INVALID_DATA, MS_STATUS_INVALID_INPUT, MS_STATUS_LIMIT_EXCEEDED,
	MS_STATUS_OK from "@std/internal/abi/status.ms",
	to_u8 from "@std/internal/c/int.ms",
	memcpy, ms_free from "@std/internal/c/memory.ms",
	ParseResult, parse_json_value from "@std/internal/json/doc.ms",
	parse_i64_span, parse_u64_span, valid_float_text from "@std/internal/json/lex.ms",
	* as jshape from "@std/internal/json/shape.ms",
	JSON_DEPTH_CEILING, STRING_MAX_LENGTH, jr_zero, sh_cptr_field, sh_i64,
	sh_opt_ptr_field, sh_ptr_field, sh_root,
	sh_shape from "@std/internal/json/shape.ms",
	member_offset from "@std/internal/json/write.ms",
	buf_put_slot from "@std/internal/runtime/buf.ms",
	I64_MAX from "@std/internal/runtime/errors.ms",
)

// Decodes a parsed `JsonValue` into a typed value laid out by a shape table.

// The decoder's state: the shape table, two reusable word buffers that `sh_shape` and
// `sh_member` fill, the current JSON path, and the first mismatch message.
export type Dec {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void]
	strict Bool
	sh List[UInt32] = [0, 0, 0, 0, 0, 0, 0, 0]
	mem List[UInt32] = [0, 0, 0, 0, 0, 0, 0, 0]
	path List[String] = []
	err String = "invalid data"
}

// One shape-table entry unpacked into plain fields.
type Shape {
	idx, size, name, first, count, elem, value UInt
	kind, flags Int
	extra UInt32
}

// A run of `cnt` members starting at `first`, decoded into `base`.
type Fields {
	first, cnt UInt
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	base Ptr[Void]
}

type MapCtx {
	key Shape
	name, v_idx, vsz UInt
	depth Int
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot, k_sl, v_sl Ptr[Void]
}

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

KIND_TYPE_NAMES List[String] := [
	"value", "Bool", "Int", "UInt", "Float", "String", "Bytes", "List", "Map", "Set"
]

fn kind_word(val &JsonValue) String {
	return match val {
		Null => "null"
		BoolValue(_) => "boolean"
		NumberValue(_) => "number"
		StringValue(_) => "string"
		ArrayValue(_) => "array"
		ObjectValue(_) => "object"
	}
}

fn number_text(hold val &JsonValue) &String? {
	return match val {
		NumberValue(text) => text
		_ => null
	}
}

fn kind_type_name(kind Int) String {
	at := kind.to_uint64_wrapping()
	if kind < 0 or at >= KIND_TYPE_NAMES.length() { return "value" }

	return KIND_TYPE_NAMES[at].clone()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn type_name(table ConstPtr[Void], kind Int, name UInt) String {
	if name != NO_NAME { return jshape.sh_str_at(table, name) }
	return kind_type_name(kind)
}

fn fail_at(var dc &Dec, msg String) Bool {
	dc.err = msg
	return false
}

fn expected_kind(var dc &Dec, expected &String, val &JsonValue) Bool {
	return fail_at(dc, f"expected {expected}, found {kind_word(val)}")
}

fn misfit(var dc &Dec, sp &Shape, val &JsonValue) Bool {
	return fail_at(
		dc, f"{kind_word(val)} does not fit {type_name(dc.table, sp.kind, sp.name)}"
	)
}

fn find_member(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	first,
	cnt UInt,
	name &String,
	var mem_buf &List[UInt32]
) UInt? {
	for i in 0..cnt {
		jshape.sh_member(table, first + i, mem_buf)
		if jshape.sh_str_at(table, mem_buf[0].to_uint64()) == name { return i }
	}

	return null
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_bool(var dc &Dec, val &JsonValue, slot Ptr[Void]) Bool {
	b := val.as_bool()
	if b == null { return expected_kind(dc, "boolean", val) }

	jshape.jr_write_u8(slot, if b { 1 } else { 0 })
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
fn decode_int(var dc &Dec, sp &Shape, val &JsonValue, slot Ptr[Void]) Bool {
	text := number_text(val)
	if text == null { return expected_kind(dc, "number", val) }

	if sp.kind == jshape.SH_UINT and sp.size == 8 {
		if text.starts_with("-") { return misfit(dc, sp, val) }

		ur := parse_u64_span(text)
		if ur == null { return misfit(dc, sp, val) }

		jshape.jr_write_u64(slot, ur.mag)
		return true
	}

	ir := parse_i64_span(text)
	if ir == null or not int_fits(sp.kind, sp.size, ir) { return misfit(dc, sp, val) }

	jshape.jr_write_int(slot, sp.size, ir)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_float(var dc &Dec, sp &Shape, val &JsonValue, slot Ptr[Void]) Bool {
	text := number_text(val)
	if text == null { return expected_kind(dc, "number", val) }
	if not valid_float_text(text) { return misfit(dc, sp, val) }

	if sp.size == 4 {
		fv := ms_os_parse_f32(text)
		if not fv.is_finite() { return misfit(dc, sp, val) }

		var x = fv
		void memcpy(slot, const_pointer_to(x), 4)
		return true
	}

	dv := ms_os_parse_f64(text)
	if not dv.is_finite() { return misfit(dc, sp, val) }

	var x = dv
	void memcpy(slot, const_pointer_to(x), 8)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_string(var dc &Dec, val &JsonValue, slot Ptr[Void]) Bool {
	text := val.as_string()
	if text == null { return expected_kind(dc, "string", val) }

	data_abi.msstd_sh_set_str(slot, text)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_bytes(var dc &Dec, sp &Shape, val &JsonValue, slot Ptr[Void]) Bool {
	text := val.as_string()
	if text == null { return expected_kind(dc, "string", val) }

	if bs := base64_decode(text) {
		data_abi.msstd_sh_set_bytes(slot, bs)
		return true
	}

	return misfit(dc, sp, val)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_scalar(var dc &Dec, sp &Shape, val &JsonValue, slot Ptr[Void]) Bool {
	if sp.kind == jshape.SH_BOOL { return decode_bool(dc, val, slot) }
	if sp.kind == jshape.SH_INT or sp.kind == jshape.SH_UINT {
		return decode_int(dc, sp, val, slot)
	}
	if sp.kind == jshape.SH_FLOAT { return decode_float(dc, sp, val, slot) }
	if sp.kind == jshape.SH_STRING { return decode_string(dc, val, slot) }
	if sp.kind == jshape.SH_BYTES { return decode_bytes(dc, sp, val, slot) }

	return misfit(dc, sp, val)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_list(var dc &Dec, sp &Shape, val &JsonValue, slot Ptr[Void], depth Int) Bool {
	items := val.as_list()
	if items == null { return expected_kind(dc, "array", val) }

	cnt := items.length()
	var el_sz UInt = 0
	data_abi.msstd_jr_list_op(0, slot, dc.table, sp.elem, cnt, pointer_to(el_sz))

	for i in 0..cnt {
		item := jshape.jr_ptr_field(slot, el_sz, i)
		jshape.jr_zero(item, el_sz)

		if not decode_with(dc, sp.elem, items[i], item, depth + 1) {
			dc.path.append(f"[{i}]")
			data_abi.msstd_jr_list_op(1, slot, dc.table, sp.elem, 0, pointer_to(el_sz))
			return false
		}

		jshape.jr_list_set_len(slot, i + 1)
	}

	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_set(var dc &Dec, sp &Shape, val &JsonValue, slot Ptr[Void], depth Int) Bool {
	items := val.as_list()
	if items == null { return expected_kind(dc, "array", val) }

	cnt := items.length()
	k_sz := load_shape(dc, sp.elem).size
	void data_abi.msstd_jr_map_op(
		0, slot, dc.table, sp.elem, jshape.NO_SHAPE, cnt, null, null
	)

	item := jshape.jr_alloc(k_sz)

	for i in 0..cnt {
		jshape.jr_zero(item, k_sz)

		if not decode_with(dc, sp.elem, items[i], item, depth + 1) {
			dc.path.append(f"[{i}]")
			void data_abi.msstd_jr_map_op(
				2, slot, dc.table, sp.elem, jshape.NO_SHAPE, 0, null, null
			)
			ms_free(item)
			return false
		}

		void data_abi.msstd_jr_map_op(
			1, slot, dc.table, sp.elem, jshape.NO_SHAPE, 0, item, item
		)
	}

	ms_free(item)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn fill_bool_key(k_sl Ptr[Void], kn &String) Bool {
	if kn != "true" and kn != "false" { return false }

	jshape.jr_write_u8(k_sl, if kn == "true" { 1 } else { 0 })
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn fill_int_key(key &Shape, k_sl Ptr[Void], kn &String) Bool {
	ir := parse_i64_span(kn)
	if ir == null { return false }

	jshape.jr_write_int(k_sl, key.size, ir)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn fill_alt_key(var dc &Dec, key &Shape, k_sl Ptr[Void], kn &String) Bool {
	idx := find_member(dc.table, key.first, key.count, kn, dc.mem)
	if idx == null { return false }

	jshape.sh_member(dc.table, key.first + idx, dc.mem)
	if dc.mem[5].to_int() != 0 { return false }

	jshape.jr_write_alt_tag(k_sl, key.flags, key.extra.to_uint64(), dc.mem[3])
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
	return fail_at(
		dc, f"object does not fit {type_name(dc.table, jshape.SH_MAP, mc.name)}"
	)
}

fn map_entry(var dc &Dec, mc &MapCtx, kn &String, child &JsonValue) Bool {
	jshape.jr_zero(mc.k_sl, mc.key.size)
	if not fill_key(dc, mc, kn) { return map_misfit(dc, mc) }

	jshape.jr_zero(mc.v_sl, mc.vsz)

	if not decode_with(dc, mc.v_idx, child, mc.v_sl, mc.depth + 1) {
		dc.path.append(f".{kn}")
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
fn decode_map(var dc &Dec, sp &Shape, val &JsonValue, slot Ptr[Void], depth Int) Bool {
	members := val.as_map()
	if members == null { return expected_kind(dc, "object", val) }

	key := load_shape(dc, sp.elem)
	v_sz := load_shape(dc, sp.value).size
	void data_abi.msstd_jr_map_op(
		0, slot, dc.table, sp.elem, sp.value, members.length(), null, null
	)

	k_sl := jshape.jr_alloc(key.size)
	v_sl := jshape.jr_alloc(v_sz)
	mc := MapCtx(
		key: key, name: sp.name, v_idx: sp.value, vsz: v_sz, depth: depth, slot: slot,
		k_sl: k_sl, v_sl: v_sl
	)
	var ok = true

	for entry in members {
		if not map_entry(dc, mc, entry.key, entry.value) {
			ok = false
			break
		}
	}

	ms_free(k_sl)
	ms_free(v_sl)
	if ok { return true }

	void data_abi.msstd_jr_map_op(2, slot, dc.table, sp.elem, sp.value, 0, null, null)
	return false
}

fn decode_container(
	var dc &Dec,
	sp &Shape,
	val &JsonValue,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void],
	depth Int
) Bool {
	if sp.kind == jshape.SH_LIST { return decode_list(dc, sp, val, slot, depth) }
	if sp.kind == jshape.SH_SET { return decode_set(dc, sp, val, slot, depth) }

	return decode_map(dc, sp, val, slot, depth)
}

fn decode_heap_optional(
	var dc &Dec,
	sp &Shape,
	val &JsonValue,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void],
	depth Int
) Bool {
	blk := jshape.jr_alloc(load_shape(dc, sp.elem).size)

	if not decode_with(dc, sp.elem, val, blk, depth + 1) {
		ms_free(blk)
		return false
	}

	jshape.jr_write_ptr(slot, blk)
	return true
}

fn decode_optional(
	var dc &Dec,
	sp &Shape,
	val &JsonValue,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void],
	depth Int
) Bool {
	if val.is_null() { return true }
	if (sp.flags & jshape.SH_FLAG_HEAP_PAYLOAD) != 0 {
		return decode_heap_optional(dc, sp, val, slot, depth)
	}

	nullable := (sp.flags & jshape.SH_FLAG_NULLABLE) != 0
	off := if nullable { 0 } else { member_offset(sp.extra) }
	target := if off == 0 { slot } else { data_abi.msstd_sh_add(slot.as_const(), off) }
	if not decode_with(dc, sp.elem, val, target, depth + 1) { return false }

	if not nullable { jshape.jr_write_u8(slot, 1) }
	return true
}

fn check_unknown_fields(var dc &Dec, fl &Fields, members &Map[String, JsonValue]) Bool {
	for entry in members {
		if find_member(dc.table, fl.first, fl.cnt, entry.key, dc.mem) == null {
			return fail_at(dc, "unknown field")
		}
	}
	return true
}

// Drops the first `upto` fields of `fl` that were already decoded.
fn drop_fields(var dc &Dec, fl &Fields, upto UInt) Void {
	for done in 0..upto {
		jshape.sh_member(dc.table, fl.first + done, dc.mem)

		e_shape := dc.mem[1].to_uint64()
		e_off := member_offset(dc.mem[2])
		data_abi.msstd_jr_drop_slot(
			dc.table, e_shape, data_abi.msstd_sh_add(fl.base.as_const(), e_off)
		)
	}
}

fn decode_field(
	var dc &Dec, fl &Fields, members &Map[String, JsonValue], i UInt, depth Int
) Bool {
	jshape.sh_member(dc.table, fl.first + i, dc.mem)

	f_shape := dc.mem[1].to_uint64()
	f_off := member_offset(dc.mem[2])
	f_flags := dc.mem[6].to_int()
	fname := jshape.sh_str_at(dc.table, dc.mem[0].to_uint64())
	slot := data_abi.msstd_sh_add(fl.base.as_const(), f_off)
	child := members.get(fname)

	if child != null {
		if decode_with(dc, f_shape, child, slot, depth + 1) { return true }

		dc.path.append(f".{fname}")
		return false
	}

	has_default := (f_flags & jshape.SH_MEMBER_DEFAULT) != 0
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

	return fail_at(dc, f"missing field \"{fname}\"")
}

fn decode_fields_checked(
	var dc &Dec, fl &Fields, members &Map[String, JsonValue], depth Int
) Bool {
	if dc.strict and not check_unknown_fields(dc, fl, members) { return false }

	for i in 0..fl.cnt {
		if not decode_field(dc, fl, members, i, depth) {
			drop_fields(dc, fl, i)
			return false
		}
	}

	return true
}

fn decode_record(
	var dc &Dec,
	sp &Shape,
	val &JsonValue,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	base Ptr[Void],
	depth Int
) Bool {
	members := val.as_map()
	if members == null { return expected_kind(dc, "object", val) }

	fl := Fields(first: sp.first, cnt: sp.count, base: base)
	return decode_fields_checked(dc, fl, members, depth)
}

fn decode_alt_payload(
	var dc &Dec,
	sp &Shape,
	members &Map[String, JsonValue],
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	base Ptr[Void],
	depth Int
) Bool {
	if members.length() != 1 { return fail_at(dc, "object is not a known variant") }

	for entry in members {
		pidx := find_member(dc.table, sp.first, sp.count, entry.key, dc.mem)
		if pidx == null { return fail_at(dc, "object is not a known variant") }

		jshape.sh_member(dc.table, sp.first + pidx, dc.mem)

		wh_tag := dc.mem[3]
		wh_first := dc.mem[4].to_uint64()
		wh_count := dc.mem[5].to_uint64()
		if wh_count == 0 {
			return fail_at(
				dc, f"object does not fit {type_name(dc.table, sp.kind, sp.name)}"
			)
		}

		pay_map := entry.value.as_map()

		if pay_map == null {
			void expected_kind(dc, "object", entry.value)
			dc.path.append(f".{entry.key}")
			return false
		}

		fl := Fields(first: wh_first, cnt: wh_count, base: base)

		if not decode_fields_checked(dc, fl, pay_map, depth) {
			dc.path.append(f".{entry.key}")
			return false
		}

		jshape.jr_write_alt_tag(base, sp.flags, sp.extra.to_uint64(), wh_tag)
		return true
	}

	return false
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_alt(var dc &Dec, sp &Shape, val &JsonValue, base Ptr[Void], depth Int) Bool {
	name := val.as_string()

	if name != null {
		pidx := find_member(dc.table, sp.first, sp.count, name, dc.mem)
		if pidx == null {
			return fail_at(dc, f"{kind_word(val)} is not a known variant")
		}

		jshape.sh_member(dc.table, sp.first + pidx, dc.mem)
		if dc.mem[5].to_uint64() != 0 { return misfit(dc, sp, val) }

		jshape.jr_write_alt_tag(base, sp.flags, sp.extra.to_uint64(), dc.mem[3])
		return true
	}

	members := val.as_map()
	if members != null { return decode_alt_payload(dc, sp, members, base, depth) }

	return fail_at(dc, f"{kind_word(val)} is not a known variant")
}

fn decode_aggregate(
	var dc &Dec,
	sp &Shape,
	val &JsonValue,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void],
	depth Int
) Bool {
	boxed := (sp.flags & jshape.SH_FLAG_BOXED) != 0
	base := if boxed { jshape.jr_alloc(sp.value) } else { slot }
	ok := if sp.kind == jshape.SH_RECORD {
		decode_record(dc, sp, val, base, depth)
	} else {
		decode_alt(dc, sp, val, base, depth)
	}
	if not boxed { return ok }

	if not ok {
		ms_free(base)
		return false
	}

	jshape.jr_write_ptr(slot, base)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_decimal(var dc &Dec, sp &Shape, val &JsonValue, slot Ptr[Void]) Bool {
	text := number_text(val)
	if text == null { return expected_kind(dc, "number", val) }
	if data_abi.msstd_decimal_parse_slot(text, slot) == 0 { return true }

	return misfit(dc, sp, val)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_bigint(var dc &Dec, sp &Shape, val &JsonValue, slot Ptr[Void]) Bool {
	text := number_text(val)
	if text == null { return expected_kind(dc, "number", val) }

	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	var big Ptr[Void]? = null

	if data_abi.msstd_bigint_parse_dec(text, pointer_to(big)) == 0 {
		b := big

		if b != null {
			jshape.jr_write_ptr(slot, b)
			return true
		}
	}

	return misfit(dc, sp, val)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_ext(var dc &Dec, sp &Shape, val &JsonValue, slot Ptr[Void]) Bool {
	if sp.kind == jshape.SH_DECIMAL { return decode_decimal(dc, sp, val, slot) }
	if sp.kind == jshape.SH_BIGINT { return decode_bigint(dc, sp, val, slot) }

	return misfit(dc, sp, val)
}

// Decodes `val` into `slot` as shape `idx`; on failure `dc.err` records where.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_with(var dc &Dec, idx UInt, val &JsonValue, slot Ptr[Void], depth Int) Bool {
	sp := load_shape(dc, idx)
	if depth >= jshape.MAX_DECODE_DEPTH { return misfit(dc, sp, val) }

	if (sp.flags & jshape.SH_FLAG_JSON_TREE) != 0 {
		dst Ptr[JsonValue] := slot
		buf_put_slot[JsonValue](dst, val.clone())
		return true
	}

	if sp.kind <= jshape.SH_BYTES { return decode_scalar(dc, sp, val, slot) }
	if sp.kind <= jshape.SH_SET { return decode_container(dc, sp, val, slot, depth) }
	if sp.kind == jshape.SH_OPTIONAL {
		return decode_optional(dc, sp, val, slot, depth)
	}
	if sp.kind <= jshape.SH_ALTERNATIVE {
		return decode_aggregate(dc, sp, val, slot, depth)
	}

	return decode_ext(dc, sp, val, slot)
}

type LimitsResult {
	status Int
	max_depth, max_values UInt = 0
}

// The fields of the C `JsonReadReq` (shape.c), 8 bytes apiece: the text, the three
// optional bounds, then the typed-decode or tree-build inputs and the outputs.
READ_TEXT := 0
READ_TABLE := 56
READ_IGNORE_UNKNOWN := 80
READ_OUT := 88
READ_ERR := 96

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn read_bound(req ConstPtr[Void], flag_at Int, var bad &Bool) UInt? {
	if sh_i64(req, flag_at) == 0 { return null }

	v := sh_i64(req, flag_at + 8).to_uint64()
	if v == null { bad = true }
	return v
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn check_limits(len UInt, req ConstPtr[Void]) LimitsResult {
	var bad = false
	max_b := read_bound(req, 8, bad)
	max_d := read_bound(req, 24, bad)
	max_v := read_bound(req, 40, bad)
	if bad { return LimitsResult(status: MS_STATUS_INVALID_INPUT) }
	if len > STRING_MAX_LENGTH or (max_b != null and len > max_b) {
		return LimitsResult(status: MS_STATUS_LIMIT_EXCEEDED)
	}

	lim_d := (max_d or JSON_DEPTH_CEILING).min(JSON_DEPTH_CEILING)
	return LimitsResult(
		status: MS_STATUS_OK, max_depth: lim_d, max_values: max_v or I64_MAX
	)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn parse_request(req ConstPtr[Void], text &String) ParseResult {
	lim := check_limits(text.length(), req)
	if lim.status != MS_STATUS_OK { return ParseResult(status: lim.status) }

	return parse_json_value(
		text, lim.max_depth, lim.max_values, sh_opt_ptr_field(req, READ_ERR)
	)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn cb_parse_tree(req ConstPtr[Void]) UInt8 {
	text := msstd_sh_read_str(sh_cptr_field(req, READ_TEXT))
	res := parse_request(req, text)
	if res.status != MS_STATUS_OK { return to_u8(res.status) }

	dst Ptr[JsonValue] := sh_ptr_field(req, READ_OUT)
	buf_put_slot[JsonValue](dst, res.value)
	return to_u8(MS_STATUS_OK)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn cb_decode(req ConstPtr[Void]) UInt8 {
	table := sh_cptr_field(req, READ_TABLE)
	text := msstd_sh_read_str(sh_cptr_field(req, READ_TEXT))
	res := parse_request(req, text)
	if res.status != MS_STATUS_OK { return to_u8(res.status) }

	var dc = Dec(table: table, strict: sh_i64(req, READ_IGNORE_UNKNOWN) == 0)
	root := sh_root(table)
	sh_shape(table, root, dc.sh)

	out := sh_ptr_field(req, READ_OUT)
	jr_zero(out, dc.sh[1].to_uint64())
	if decode_with(dc, root, res.value, out, 0) { return to_u8(MS_STATUS_OK) }

	err := sh_opt_ptr_field(req, READ_ERR)
	if err != null {
		msstd_sh_set_err(
			err, f"invalid data: at ${dc.path.reversed().join("")}: {dc.err}"
		)
	}
	return to_u8(MS_STATUS_INVALID_DATA)
}

export fn json_read_register() Void {
	msstd_json_read_register(c_fn(cb_parse_tree), c_fn(cb_decode))
}
