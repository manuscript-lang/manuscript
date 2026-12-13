// ms: allow_effect ffi

// Every native of the data domain that Manuscript code calls: the one place these C
// functions are declared.

import (
	Bytes from "@std/bytes.ms",
	CFn, CInt, ConstPtr, Ptr from "@std/c.ms",
	Regex from "@std/regex.ms",

	MsRegexFailure, RegexOwner, RegexScratch from "@std/internal/abi/types.ms",
)

// Native parse bounds; `parse` and `json_reader` build them from `JsonOptions`.
export type JsonLimits {
	max_bytes, max_depth, max_values UInt?
}

// ms: allow MSL143 the BIGNUM is stored through a slot of the decoded value's own type
export extern fn msstd_bigint_parse_dec(s String, out Ptr[Ptr[Void]?]) UInt8

// ms: allow MSL143 the decimal is written into a slot of the decoded value's own type
export extern fn msstd_decimal_parse_slot(text String, slot Ptr[Void]) UInt8

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn msstd_sh_add(base ConstPtr[Void], off Int) Ptr[Void]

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

// The compiler passes each call the shape table of `T` (src/abi/shape.h) as a hidden
// first argument; the natives are `msstd_json_decode` and `msstd_json_stringify` in
// src/runtime/std/shape.c.
export extern fn msstd_json_decode[T](
	text String, limits JsonLimits, ignore_unknown_fields Bool
) T!

export extern fn msstd_json_stringify[T](
	value T, max_bytes, indent UInt?, strict, html_safe Bool
) String!

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn msstd_sh_read_str(value ConstPtr[Void]) String

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn msstd_sh_read_bytes(value ConstPtr[Void]) Bytes

export extern fn msstd_sh_text_at(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	idx UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	value ConstPtr[Void]
) String

export extern fn msstd_sh_object_text(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	idx UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	value ConstPtr[Void],
	found Ptr[CInt]
) String

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn msstd_sh_set_str(dst Ptr[Void], s String) Void

export extern fn msstd_json_write_ready() CInt

// ms: allow MSL143 the shape walker reads erased memory by byte offset
export extern fn msstd_json_write_register(cb CFn[fn(ConstPtr[Void]) UInt8]) Void

export extern fn msstd_sh_json_hook(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	idx UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot ConstPtr[Void],
	limit,
	width,
	base_depth UInt,
	html_safe UInt8,
	rc_out Ptr[CInt],
	status_out,
	lost_out Ptr[UInt8]
) String

export extern fn ms_regex_compile(pattern Bytes, var failure &MsRegexFailure) Regex!

export extern fn ms_regex_slots(re Regex) UInt

export extern fn ms_regex_group_name(re Regex, group UInt) String

export extern fn ms_regex_scratch_take(
	re Regex, var owner &Ptr[RegexOwner]?
) Ptr[RegexScratch]?

export extern fn ms_regex_scratch_put(
	owner Ptr[RegexOwner]?, scratch Ptr[RegexScratch]?
) Void

export extern fn ms_regex_exec(
	re Regex, scratch Ptr[RegexScratch]?, subject Bytes, start UInt
) Int

export extern fn ms_regex_offset(scratch Ptr[RegexScratch]?, slot UInt) UInt

export extern fn ms_regex_copy_slots(
	scratch Ptr[RegexScratch]?, var slots &List[UInt]
) Void
