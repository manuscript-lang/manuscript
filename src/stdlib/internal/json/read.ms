// ms: allow_effect ffi
// Native JSON read entry points: `json_read_register` installs the tree and typed
// decoders.

import (
	ConstPtr, c_fn from "@std/c.ms",

	msstd_json_read_ready, msstd_json_read_register, msstd_sh_read_str,
	msstd_sh_set_err from "@std/internal/abi/data.ms",
	MS_STATUS_FAILED, MS_STATUS_INVALID_DATA, MS_STATUS_INVALID_INPUT,
	MS_STATUS_LIMIT_EXCEEDED, MS_STATUS_OK from "@std/internal/abi/status.ms",
	to_u8 from "@std/internal/c/int.ms",
	Dec, decode_with from "@std/internal/json/decode.ms",
	empty_doc, scan_into_doc from "@std/internal/json/doc.ms",
	JSON_DEPTH_CEILING, STRING_MAX_LENGTH, jr_desc_valid, jr_zero, sh_cptr, sh_i64,
	sh_opt_ptr_field, sh_ptr_field from "@std/internal/json/ffi.ms",
	format_mismatch from "@std/internal/json/mismatch.ms",
	sh_root, sh_shape from "@std/internal/json/shape.ms",
	build_tree from "@std/internal/json/tree.ms",
	I64_MAX from "@std/internal/runtime/count.ms",
)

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
