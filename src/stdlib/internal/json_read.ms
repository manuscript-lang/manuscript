// ms: allow_effect ffi
// Native JSON read entry points: `json_read_register` installs the tree and typed
// decoders.

import (
	ConstPtr, Ptr, c_fn from "@std/c.ms",

	Dec, decode_with from "@std/internal/json_decode.ms",
	empty_doc, scan_into_doc from "@std/internal/json_doc.ms",
	I64_MAX,
	JSON_DEPTH_CEILING,
	MS_STATUS_FAILED,
	MS_STATUS_INVALID_DATA,
	MS_STATUS_INVALID_INPUT,
	MS_STATUS_LIMIT_EXCEEDED,
	MS_STATUS_OK,
	STRING_MAX_LENGTH,
	jr_desc_valid,
	jr_zero,
	msstd_json_read_ready,
	msstd_json_read_register,
	msstd_sh_read_str,
	msstd_sh_set_str,
	sh_root,
	sh_shape from "@std/internal/json_ffi.ms",
	format_mismatch from "@std/internal/json_mismatch.ms",
	build_tree from "@std/internal/json_tree.ms",
)

type LimitsResult {
	status, max_depth, max_values Int
}

// The optional input-size, nesting and value-count bounds a caller passed.
type Bounds {
	has_b, has_d, has_v Bool
	max_b, max_d, max_v Int
}

fn negative_bound(b Bounds) Bool {
	if b.has_b and b.max_b < 0 { return true }
	if b.has_d and b.max_d < 0 { return true }

	return b.has_v and b.max_v < 0
}

fn check_limits(len Int, b Bounds) LimitsResult {
	if negative_bound(b) {
		return LimitsResult(
			status: MS_STATUS_INVALID_INPUT, max_depth: 0, max_values: 0
		)
	}
	if len > STRING_MAX_LENGTH or (b.has_b and len > b.max_b) {
		return LimitsResult(
			status: MS_STATUS_LIMIT_EXCEEDED, max_depth: 0, max_values: 0
		)
	}

	lim_d := if b.has_d and b.max_d < JSON_DEPTH_CEILING { b.max_d } else { JSON_DEPTH_CEILING }
	lim_v := if b.has_v { b.max_v } else { I64_MAX }
	return LimitsResult(status: MS_STATUS_OK, max_depth: lim_d, max_values: lim_v)
}

fn status_byte(st Int) UInt8 {
	return st.to_uint8() or 0
}

fn cb_parse_tree(
	text_ptr ConstPtr[Void], has_b UInt8, max_b Int64, has_d UInt8, max_d Int64,
	has_v UInt8, max_v Int64, desc, ctor ConstPtr[Void], out Ptr[Void], err Ptr[Void]?
) UInt8 {
	text := msstd_sh_read_str(text_ptr)
	bounds := Bounds(
		has_b: has_b != 0, has_d: has_d != 0, has_v: has_v != 0, max_b: max_b.to_int(),
		max_d: max_d.to_int(), max_v: max_v.to_int()
	)
	lim := check_limits(text.length(), bounds)
	if lim.status != MS_STATUS_OK { return status_byte(lim.status) }
	if not jr_desc_valid(desc) { return status_byte(MS_STATUS_FAILED) }

	var doc = empty_doc()
	st := scan_into_doc(text, lim.max_depth, lim.max_values, doc, err)
	if st != MS_STATUS_OK { return status_byte(st) }
	if doc.nodes.is_empty() { return status_byte(MS_STATUS_FAILED) }
	if build_tree(doc, doc.root, desc, ctor, out) { return status_byte(MS_STATUS_OK) }

	return status_byte(MS_STATUS_FAILED)
}

fn cb_decode(
	table, text_ptr ConstPtr[Void], has_b UInt8, max_b Int64, has_d UInt8, max_d Int64,
	has_v UInt8, max_v Int64, ignore_unknown UInt8, out Ptr[Void], err Ptr[Void]?
) UInt8 {
	text := msstd_sh_read_str(text_ptr)
	bounds := Bounds(
		has_b: has_b != 0, has_d: has_d != 0, has_v: has_v != 0, max_b: max_b.to_int(),
		max_d: max_d.to_int(), max_v: max_v.to_int()
	)
	lim := check_limits(text.length(), bounds)
	if lim.status != MS_STATUS_OK { return status_byte(lim.status) }

	var doc = empty_doc()
	st := scan_into_doc(text, lim.max_depth, lim.max_values, doc, err)
	if st != MS_STATUS_OK { return status_byte(st) }

	var dc = Dec(
		doc: doc, table: table, strict: ignore_unknown == 0,
		sh: [0, 0, 0, 0, 0, 0, 0, 0], mem: [0, 0, 0, 0, 0, 0, 0, 0]
	)
	root := sh_root(table)
	sh_shape(table, root, dc.sh)
	jr_zero(out, dc.sh[1].to_int())
	if decode_with(dc, root, dc.doc.root, out, 0) { return status_byte(MS_STATUS_OK) }

	if err != null { msstd_sh_set_str(err, format_mismatch(dc.doc)) }
	return status_byte(MS_STATUS_INVALID_DATA)
}

export fn json_read_register() Void {
	if msstd_json_read_ready() != 0 { return }

	msstd_json_read_register(c_fn(cb_parse_tree), c_fn(cb_decode))
}
