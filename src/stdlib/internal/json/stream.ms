// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	ConstPtr, Ptr, c_fn, const_pointer_to, pointer_to from "@std/c.ms",
	JsonValue from "@std/data/json.ms",

	memcpy, ms_free, to_u8 from "@std/internal/abi/c.ms",
	* as data_abi from "@std/internal/abi/data.ms",
	msstd_json_read_register, msstd_sh_read_str,
	msstd_sh_set_err from "@std/internal/abi/data.ms",
	MS_STATUS_INVALID_DATA, MS_STATUS_INVALID_INPUT, MS_STATUS_LIMIT_EXCEEDED,
	MS_STATUS_OK from "@std/internal/abi/status.ms",
	Dec, decode_with from "@std/internal/json/decode.ms",
	ParseResult, parse_json_value from "@std/internal/json/doc.ms",
	Scanner, read_string, scan_number, skip_space, starts_with_bytes,
	valid_float_text from "@std/internal/json/lex.ms",
	* as jshape from "@std/internal/json/shape.ms",
	JSON_DEPTH_CEILING, STRING_MAX_LENGTH, sh_at, sh_cptr_field, sh_i64,
	sh_members_base, sh_opt_ptr_field, sh_ptr_field, sh_read_u8, sh_shapes_base,
	sh_strings_base, sh_u32, sh_u32_raw from "@std/internal/json/shape.ms",
	member_offset from "@std/internal/json/write.ms",
	I64_MAX from "@std/internal/runtime/errors.ms",
	ptr_byte_add, ptr_init from "@std/internal/runtime/mem.ms",
	first_string_special from "@std/internal/text/ascii.ms",
)

// Direct streaming typed JSON decoder. Decodes straight from UTF-8 bytes into the
// target shape slot without materializing an intermediate `JsonValue` tree. Any syntax
// error, limit hit, mismatch, or unsupported shape cleanly drops partial state and
// falls back to `parse_json_value` + `decode_with` before user defaults run.

type StreamState {
	text &String
	raw &Bytes
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void]
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	shapes ConstPtr[Void]
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	members ConstPtr[Void]
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	strings ConstPtr[Void]
	sc Scanner
	unwound Bool = false
	// A nested default turns the current pass into validation. A discarded record
	// is valid input but contributes no initialized slot to its parent.
	discarded, retry, validated Bool = false
}

type SShape {
	size, first, count, elem, value UInt
	kind, flags Int
	extra UInt32
}

type SFields {
	first, cnt UInt
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	base Ptr[Void]
}

type RecProgress {
	expect UInt = 0
	seen, live UInt64 = 0
}

fn s_shape(st &StreamState, idx UInt) SShape {
	sp := sh_at(st.shapes, idx * 32).as_const()
	w0 := sh_u32_raw(sp, 0).to_int()
	return SShape(
		kind: w0 & 255, flags: (w0 >>> 8) & 255, size: sh_u32(sp, 4),
		first: sh_u32(sp, 12), count: sh_u32(sp, 16), elem: sh_u32(sp, 20),
		value: sh_u32(sp, 24), extra: sh_u32_raw(sp, 28)
	)
}

fn s_int_fits(kind Int, size UInt, v Int) Bool {
	if size >= 8 { return true }

	bits := (size * 8).to_int() or 64
	if kind == jshape.SH_UINT { return v >= 0 and v < (1 << bits) }

	half := 1 << (bits - 1)
	return v >= -half and v < half
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn stream_bool(var st &StreamState, slot Ptr[Void]) Bool {
	c := st.raw.get(st.sc.pos)

	if c == b't' and starts_with_bytes(st.raw, st.sc.n, st.sc.pos, "true") {
		st.sc.pos += 4
		jshape.jr_write_u8(slot, 1)
		return true
	}

	if c == b'f' and starts_with_bytes(st.raw, st.sc.n, st.sc.pos, "false") {
		st.sc.pos += 5
		jshape.jr_write_u8(slot, 0)
		return true
	}

	return false
}

fn is_digit_b(b UInt8) Bool {
	return b >= b'0' and b <= b'9'
}

fn is_float_trail(raw &Bytes, i, n UInt) Bool {
	if i >= n { return false }

	nxt := raw.get(i)
	return nxt == b'.' or nxt == b'e' or nxt == b'E'
}

fn scan_uint_digits(raw &Bytes, n UInt, var pos &UInt) Int? {
	first_d := raw.get(pos)
	if not is_digit_b(first_d) { return null }

	var acc = (first_d - b'0').to_int()
	pos += 1

	if first_d == b'0' {
		if pos < n and is_digit_b(raw.get(pos)) { return null }
		return acc
	}

	var digits = 1

	while pos < n {
		b := raw.get(pos)
		if not is_digit_b(b) { break }

		digits += 1
		if digits > 17 { return null }

		acc = acc * 10 + (b - b'0').to_int()
		pos += 1
	}

	return acc
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn stream_int(var st &StreamState, sp &SShape, slot Ptr[Void]) Bool {
	var i = st.sc.pos
	n := st.sc.n
	neg := st.raw.get(i) == b'-'

	if neg {
		if sp.kind == jshape.SH_UINT or i + 1 >= n { return false }

		i += 1
	}

	acc := scan_uint_digits(st.raw, n, i)
	if acc == null or is_float_trail(st.raw, i, n) { return false }

	val := if neg { -acc } else { acc }
	if not s_int_fits(sp.kind, sp.size, val) { return false }

	st.sc.pos = i
	jshape.jr_write_int(slot, sp.size, val)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn stream_float(var st &StreamState, sp &SShape, slot Ptr[Void]) Bool {
	s := st.sc.pos
	if not scan_number(st.raw, st.sc) { return false }

	num := st.text.view(s, st.sc.pos)
	if not valid_float_text(num) { return false }

	if sp.size == 4 {
		fv := data_abi.ms_os_parse_f32(num)
		if not fv.is_finite() { return false }

		var x = fv
		void memcpy(slot, const_pointer_to(x), 4)
		return true
	}

	dv := num.parse_float()
	if dv == null or not dv.is_finite() { return false }

	var x = dv
	void memcpy(slot, const_pointer_to(x), 8)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn stream_string(var st &StreamState, slot Ptr[Void]) Bool {
	if st.raw.get(st.sc.pos) != b'"' { return false }

	rs := read_string(st.text, st.raw, st.sc)
	if rs == null { return false }

	dst Ptr[String] := slot
	ptr_init[String](dst, rs)
	return true
}

fn key_matches_cstr(
	raw &Bytes,
	start,
	end UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	cstr ConstPtr[Void]
) Bool {
	len := end - start
	var i UInt = 0

	while i < len {
		b := sh_read_u8(sh_at(cstr, i).as_const())
		if b == 0 or b != raw.get(start + i) { return false }

		i += 1
	}

	return sh_read_u8(sh_at(cstr, len).as_const()) == 0
}

fn match_field(st &StreamState, fl &SFields, start, end, expect UInt) UInt? {
	if expect < fl.cnt {
		mp := sh_at(st.members, (fl.first + expect) * 32).as_const()
		cstr := sh_at(st.strings, sh_u32(mp, 0)).as_const()
		if key_matches_cstr(st.raw, start, end, cstr) { return expect }
	}

	for i in 0..fl.cnt {
		if i == expect { continue }

		mp := sh_at(st.members, (fl.first + i) * 32).as_const()
		cstr := sh_at(st.strings, sh_u32(mp, 0)).as_const()
		if key_matches_cstr(st.raw, start, end, cstr) { return i }
	}

	return null
}

fn bit_of(i UInt) UInt64 {
	one UInt64 := 1
	return one << i.to_int_wrapping()
}

fn drop_seen_fields(st &StreamState, fl &SFields, seen UInt64) Void {
	for i in 0..fl.cnt {
		if (seen & bit_of(i)) == 0 { continue }

		mp := sh_at(st.members, (fl.first + i) * 32).as_const()
		e_shape := sh_u32(mp, 4)
		e_off := member_offset(sh_u32_raw(mp, 8))
		data_abi.msstd_jr_drop_slot(
			st.table, e_shape, ptr_byte_add(fl.base.as_const(), e_off)
		)
	}
}

// A root record can run defaults at EOF. For nested records finish validating
// the document first, then repeat the same typed walk with defaults enabled.
fn stream_default(
	var st &StreamState,
	fl &SFields,
	i UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void],
	depth Int
) Int32 {
	if not st.validated {
		if depth != 0 or st.retry {
			st.retry = true
			st.discarded = true
			return -1
		}

		skip_space(st.raw, st.sc)
		if st.sc.pos != st.sc.n { return -1 }

		st.validated = true
	}

	rc := data_abi.msstd_jr_run_default(
		st.table, fl.first + i, slot, fl.base.as_const()
	)
	if rc < 0 { st.unwound = true }
	return rc
}

fn finish_absent_fields(
	var st &StreamState, fl &SFields, prog &RecProgress, depth Int
) Bool {
	var live = prog.live

	for i in 0..fl.cnt {
		bit := bit_of(i)
		if (prog.seen & bit) != 0 { continue }

		mp := sh_at(st.members, (fl.first + i) * 32).as_const()
		f_shape := sh_u32(mp, 4)
		slot := ptr_byte_add(fl.base.as_const(), member_offset(sh_u32_raw(mp, 8)))

		if (sh_u32_raw(mp, 24).to_int() & jshape.SH_MEMBER_DEFAULT) != 0 {
			rc := stream_default(st, fl, i, slot, depth)

			if rc < 0 {
				drop_seen_fields(st, fl, live)
				return st.discarded
			}

			if rc != 0 {
				live = live | bit
				continue
			}
		}

		fs := s_shape(st, f_shape)
		if jshape.jr_absent_ok(fs.kind, fs.flags, slot) { continue }

		drop_seen_fields(st, fl, live)
		return false
	}

	if prog.live != prog.seen {
		drop_seen_fields(st, fl, live)
		st.discarded = true
	}

	return true
}

fn mark_initialized(var st &StreamState, var prog &RecProgress, bit UInt64) Void {
	if st.discarded { st.discarded = false } else { prog.live = prog.live | bit }
}

fn stream_record_member(
	var st &StreamState, fl &SFields, var prog &RecProgress, depth Int
) Bool {
	if st.sc.pos >= st.sc.n or st.raw.get(st.sc.pos) != b'"' { return false }

	kstart := st.sc.pos + 1
	kend := first_string_special(st.raw, st.sc.n, kstart)
	if kend >= st.sc.n or st.raw.get(kend) != b'"' { return false }

	st.sc.pos = kend + 1
	skip_space(st.raw, st.sc)
	if st.sc.pos >= st.sc.n or st.raw.get(st.sc.pos) != b':' { return false }

	st.sc.pos += 1

	fidx := match_field(st, fl, kstart, kend, prog.expect)
	if fidx == null { return false }

	bit := bit_of(fidx)
	if (prog.seen & bit) != 0 { return false }

	prog.expect = fidx + 1

	mp := sh_at(st.members, (fl.first + fidx) * 32).as_const()
	f_shape := sh_u32(mp, 4)
	slot := ptr_byte_add(fl.base.as_const(), member_offset(sh_u32_raw(mp, 8)))
	if not stream_value(st, f_shape, slot, depth + 1) { return false }

	prog.seen = prog.seen | bit
	mark_initialized(st, prog, bit)
	return true
}

fn stream_record_loop(
	var st &StreamState, fl &SFields, var prog &RecProgress, depth Int
) Bool {
	while true {
		if not stream_record_member(st, fl, prog, depth) { return false }

		skip_space(st.raw, st.sc)
		if st.sc.pos >= st.sc.n { return false }

		sep := st.raw.get(st.sc.pos)
		st.sc.pos += 1
		if sep == b'}' { return true }
		if sep != b',' { return false }

		skip_space(st.raw, st.sc)
	}
}

fn stream_record(var st &StreamState, fl &SFields, depth Int) Bool {
	if fl.cnt > 64 or st.raw.get(st.sc.pos) != b'{' { return false }
	if depth.to_uint64_wrapping() + 1 > st.sc.max_depth { return false }

	st.sc.pos += 1
	skip_space(st.raw, st.sc)
	if st.sc.pos >= st.sc.n { return false }

	if st.raw.get(st.sc.pos) == b'}' {
		st.sc.pos += 1
		return finish_absent_fields(st, fl, RecProgress(), depth)
	}

	var prog = RecProgress()

	if not stream_record_loop(st, fl, prog, depth) {
		drop_seen_fields(st, fl, prog.live)
		return false
	}

	if fl.cnt < 64 and prog.live == (bit_of(fl.cnt) - 1) { return true }

	return finish_absent_fields(st, fl, prog, depth)
}

fn stream_list_elems(
	var st &StreamState,
	elem_idx UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void],
	depth Int
) Bool {
	var esz UInt = 0
	data_abi.msstd_jr_list_op(0, slot, st.table, elem_idx, 4, pointer_to(esz))

	var cap UInt = 4
	var len UInt = 0
	var data = jshape.sh_ptr_field(slot.as_const(), 0)

	while true {
		if len == cap {
			var new_cap UInt = 0
			data_abi.msstd_jr_list_op(
				2, slot, st.table, elem_idx, 1, pointer_to(new_cap)
			)
			cap = new_cap
			data = jshape.sh_ptr_field(slot.as_const(), 0)
		}

		item := sh_at(data.as_const(), len * esz)
		jshape.jr_zero(item, esz)

		if not stream_value(st, elem_idx, item, depth + 1) {
			data_abi.msstd_jr_list_op(1, slot, st.table, elem_idx, 0, pointer_to(esz))
			return false
		}

		if st.discarded {
			st.discarded = false
		} else {
			len += 1
			jshape.jr_list_set_len(slot, len)
		}

		skip_space(st.raw, st.sc)

		if st.sc.pos >= st.sc.n {
			data_abi.msstd_jr_list_op(1, slot, st.table, elem_idx, 0, pointer_to(esz))
			return false
		}

		sep := st.raw.get(st.sc.pos)
		st.sc.pos += 1
		if sep == b']' { return true }

		if sep != b',' {
			data_abi.msstd_jr_list_op(1, slot, st.table, elem_idx, 0, pointer_to(esz))
			return false
		}
	}
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn stream_list(var st &StreamState, sp &SShape, slot Ptr[Void], depth Int) Bool {
	if st.raw.get(st.sc.pos) != b'[' { return false }
	if depth.to_uint64_wrapping() + 1 > st.sc.max_depth { return false }

	st.sc.pos += 1
	skip_space(st.raw, st.sc)
	if st.sc.pos >= st.sc.n { return false }

	if st.raw.get(st.sc.pos) == b']' {
		st.sc.pos += 1

		var esz UInt = 0
		data_abi.msstd_jr_list_op(0, slot, st.table, sp.elem, 0, pointer_to(esz))
		return true
	}

	return stream_list_elems(st, sp.elem, slot, depth)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn stream_optional(var st &StreamState, sp &SShape, slot Ptr[Void], depth Int) Bool {
	if (
		st.raw.get(st.sc.pos) == b'n'
		and starts_with_bytes(st.raw, st.sc.n, st.sc.pos, "null")
	) {
		st.sc.pos += 4
		return jshape.jr_write_none(sp.flags, slot)
	}

	if (sp.flags & jshape.SH_FLAG_HEAP_PAYLOAD) != 0 { return false }

	nullable := (sp.flags & jshape.SH_FLAG_NULLABLE) != 0
	off := if nullable { 0 } else { member_offset(sp.extra) }
	target := if off == 0 { slot } else { ptr_byte_add(slot.as_const(), off) }
	st.sc.count -= 1
	if not stream_value(st, sp.elem, target, depth) { return false }

	if not nullable and not st.discarded { jshape.jr_write_u8(slot, 1) }
	return true
}

fn stream_boxed_record(
	var st &StreamState,
	sp &SShape,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot Ptr[Void],
	depth Int
) Bool {
	boxed := (sp.flags & jshape.SH_FLAG_BOXED) != 0
	base := if boxed { jshape.jr_alloc(sp.value) } else { slot }
	fl := SFields(first: sp.first, cnt: sp.count, base: base)
	ok := stream_record(st, fl, depth)
	if not boxed { return ok }

	if not ok or st.discarded {
		ms_free(base)
		return ok
	}

	jshape.jr_write_ptr(slot, base)
	return true
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn stream_scalar(var st &StreamState, sp &SShape, slot Ptr[Void]) Bool {
	if sp.kind == jshape.SH_STRING { return stream_string(st, slot) }
	if sp.kind == jshape.SH_INT or sp.kind == jshape.SH_UINT {
		return stream_int(st, sp, slot)
	}
	if sp.kind == jshape.SH_BOOL { return stream_bool(st, slot) }
	if sp.kind == jshape.SH_FLOAT { return stream_float(st, sp, slot) }

	return false
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn stream_value(var st &StreamState, idx UInt, slot Ptr[Void], depth Int) Bool {
	st.sc.count += 1
	if st.sc.count > st.sc.max_values or depth >= jshape.MAX_DECODE_DEPTH {
		return false
	}

	skip_space(st.raw, st.sc)
	if st.sc.pos >= st.sc.n { return false }

	sp := s_shape(st, idx)
	if jshape.sh_is_json_tree(sp.kind, sp.flags) { return false }
	if (sp.flags & (jshape.SH_FLAG_JSON_FORM | jshape.SH_FLAG_NAME_ONLY)) != 0 {
		return false
	}
	if sp.kind <= jshape.SH_STRING { return stream_scalar(st, sp, slot) }
	if sp.kind == jshape.SH_LIST { return stream_list(st, sp, slot, depth) }
	if sp.kind == jshape.SH_RECORD { return stream_boxed_record(st, sp, slot, depth) }
	if sp.kind == jshape.SH_OPTIONAL { return stream_optional(st, sp, slot, depth) }

	return false
}

fn stream_failure(st &StreamState) UInt8? {
	if st.unwound { return 255 }
	if st.validated { return to_u8(MS_STATUS_INVALID_DATA) }

	return null
}

// Attempts direct streaming typed decode from a C `JsonReadReq` into its `out` slot.
// Returns the callback status, or null to fall back before running user code.
fn try_stream_decode(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	req ConstPtr[Void],
	text &String,
	max_depth,
	max_values UInt
) UInt8? {
	table := sh_cptr_field(req, READ_TABLE)
	root := jshape.sh_root(table)
	out := sh_ptr_field(req, READ_OUT)
	shapes := sh_shapes_base(table)
	jshape.jr_zero(out, sh_u32(sh_at(shapes, root * 32).as_const(), 4))

	raw := text.view_bytes()
	var st = StreamState(
		text: text, raw: raw, table: table, shapes: shapes,
		members: sh_members_base(table), strings: sh_strings_base(table),
		sc: Scanner(n: raw.length(), max_depth: max_depth, max_values: max_values)
	)
	if not stream_value(st, root, out, 0) { return stream_failure(st) }

	skip_space(st.raw, st.sc)
	if st.sc.pos == st.sc.n and not st.retry { return 0 }

	if not st.discarded { data_abi.msstd_jr_drop_slot(table, root, out) }
	if st.sc.pos != st.sc.n { return stream_failure(st) }

	st.sc.pos = 0
	st.sc.count = 0
	st.discarded = false
	st.validated = true
	jshape.jr_zero(out, sh_u32(sh_at(shapes, root * 32).as_const(), 4))

	// Once defaults are enabled a failed decode must never fall back and replay them.
	if not stream_value(st, root, out, 0) { return stream_failure(st) }

	return 0
}

type LimitsResult {
	status Int
	max_depth, max_values UInt = 0
}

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
	ptr_init[JsonValue](dst, res.value)
	return to_u8(MS_STATUS_OK)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn decode_tree(var dc &Dec, root UInt, val &JsonValue, out Ptr[Void]) Bool {
	size := jshape.sh_load(dc.shapes, root).size
	jshape.jr_zero(out, size)
	if decode_with(dc, root, val, out, 0) { return true }
	if not dc.pending { return false }

	dc.path = []
	dc.checking = true
	jshape.jr_zero(out, size)
	if not decode_with(dc, root, val, out, 0) { return false }

	dc.checking = false
	jshape.jr_zero(out, size)
	return decode_with(dc, root, val, out, 0)
}

// The fields of the C `JsonReadReq` (shape.c), 8 bytes apiece: the text, the three
// optional bounds, then the typed-decode or tree-build inputs and the outputs.
READ_TEXT := 0
READ_TABLE := 56
READ_IGNORE_UNKNOWN := 80
READ_OUT := 88
READ_ERR := 96

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn cb_decode(req ConstPtr[Void]) UInt8 {
	text := msstd_sh_read_str(sh_cptr_field(req, READ_TEXT))
	lim := check_limits(text.length(), req)
	if lim.status != MS_STATUS_OK { return to_u8(lim.status) }

	sr := try_stream_decode(req, text, lim.max_depth, lim.max_values)
	if sr != null { return sr }

	err := sh_opt_ptr_field(req, READ_ERR)
	res := parse_json_value(text, lim.max_depth, lim.max_values, err)
	if res.status != MS_STATUS_OK { return to_u8(res.status) }

	table := sh_cptr_field(req, READ_TABLE)
	var dc = Dec(
		table: table, shapes: sh_shapes_base(table), members: sh_members_base(table),
		strict: sh_i64(req, READ_IGNORE_UNKNOWN) == 0
	)
	root := jshape.sh_root(table)
	out := sh_ptr_field(req, READ_OUT)
	if decode_tree(dc, root, res.value, out) { return 0 }
	if dc.unwound { return 255 }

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
