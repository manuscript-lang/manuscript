// ms: allow_effect ffi

// Static read-only data, MsTypeDesc globals, string literals, and interface
// vtables with Cranelift data/function relocations.
import (
	Bytes from "@std/bytes.ms",
	bit_and, shift_right_unsigned from "@std/math/math.ms",

	TY_ERROR_VAL,
	declare_internal_sig,
	declare_thunk_sig,
	map_or_set_idx,
	result_ok_type,
	type_layout from "./cl_abi.ms",
	CL_EXPORT,
	CL_EXT_NONE,
	CL_I64,
	CL_I8,
	CL_IMPORT,
	CL_LOCAL,
	CL_RELOC_DATA,
	CL_RELOC_FUNC,
	ms_cl_declare_data,
	ms_cl_declare_func,
	ms_cl_define_data,
	ms_cl_sig_new,
	ms_cl_sig_param,
	ms_cl_sig_ret from "./cl_ffi.ms",
	MirCgu,
	MirCguPlan,
	cgu_fn_symbol_by_name,
	cgu_is_runtime_desc_sym,
	cgu_shape_sym,
	cgu_tree_ctor_sym,
	cgu_type_desc_sym,
	cgu_vtable_sym from "@mir/cgu.ms",
	described_kinds,
	described_type,
	native_symbol,
	shape_addr_in_param from "@mir/described.ms",
	MIR_TY_BOOL,
	MIR_TY_ENUM_BASE,
	MIR_TY_FLOAT32,
	MIR_TY_FLOAT64,
	MIR_TY_FN_BASE,
	MIR_TY_INT,
	MIR_TY_INT16,
	MIR_TY_INT32,
	MIR_TY_INT8,
	MIR_TY_LIST_BASE,
	MIR_TY_MAP_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_PROMISE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_SET_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MIR_TY_UINT16,
	MIR_TY_UINT32,
	MIR_TY_UINT64,
	MIR_TY_UINT8,
	MIR_TY_VOID,
	MOP_BOX_COPY_DEEP,
	MOP_CALL,
	MOP_DROP,
	MOP_ENV_CLONE,
	MOP_IFACE_BOX,
	MOP_IFACE_IS,
	MOP_VALUE_COPY,
	MirModule,
	mir_is_bytes,
	mir_is_result,
	mir_result_err,
	mir_result_ok from "@mir/mir.ms",
	enum_needs_drop, struct_needs_drop, type_needs_drop from "@mir/needs_drop.ms",
	SK_ALTERNATIVE,
	SK_LIST,
	SK_MAP,
	SK_RECORD,
	SK_SET,
	ShapeBuild,
	image_bytes,
	is_json_tree,
	is_scalar_kind,
	shape_json_hook,
	shape_of,
	shape_text_hook,
	wants_descriptor from "@mir/shape_image.ms",
	NS_SHAPE, NS_TREE_CTOR from "@natives/native_sig_types.ms",
)

export type ClShapeDefault {
	wrapper_fid, target_fid, field_ty UInt32
}

export type ClIfaceVtable {
	cty, isid, data_id UInt32
	thunk_ids List[UInt32]
}

export type ClDataTable {
	str_data Map[String, UInt32]
	// The data of each constant list, by function and list (`MOP_LIST_CONST_VIEW`).
	list_data Map[String, UInt32]
	nl_bytes_id, nl_str_id, err_prefix_id, err_nl_id, desc_int, desc_bool, desc_string, desc_bytes, desc_float, desc_float32, desc_i8, desc_i16, desc_i32 UInt32
	desc_structs List[UInt32]
	desc_enums List[UInt32]
	desc_lists List[UInt32]
	desc_maps List[UInt32]
	desc_extra Map[UInt32, UInt32]
	drop_fns Map[UInt32, UInt32]
	copy_fns Map[UInt32, UInt32]
	glue_tys List[UInt32]
	vtables List[ClIfaceVtable]
	vtable_map Map[String, UInt32]
	shape_data Map[UInt32, UInt32]
	shape_defaults List[ClShapeDefault] = []
	shape_default_fns Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	tree_ctor_fns Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	json_parse_tree_fn UInt32 = 0
	eq_fns Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	hash_fns Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	opt_eq_hash_tys List[UInt32] = []
	shape_eq_hash_tys List[UInt32] = []
	fn_name_to_idx Map[String, Int] = Map[String, Int]()
}

fn int_to_u8(v Int) UInt8 {
	var rem = v % 256
	if rem < 0 { rem += 256 }

	var out UInt8 = 0

	while rem >= 16 {
		out += 16
		rem -= 16
	}

	while rem > 0 {
		out += 1
		rem -= 1
	}

	return out
}

fn push_u32_le(var out List[UInt8], v UInt32) Void {
	vi := v.to_int()
	out.append(int_to_u8(vi))
	out.append(int_to_u8(vi / 256))
	out.append(int_to_u8(vi / 65536))
	out.append(int_to_u8(vi / 16777216))
}

fn push_i64_le(var out List[UInt8], v Int) Void {
	for k in 0..8 {
		out.append(int_to_u8(bit_and(shift_right_unsigned(v, 8 * k), 255)))
	}
}

fn push_zeros(var out List[UInt8], count Int) Void {
	for _i in 0..count {
		out.append(0)
	}
}

fn define_type_desc_glue(
	c UInt64,
	data_id,
	size,
	align,
	kind UInt32,
	has_inner0 Bool,
	inner0 UInt32,
	has_inner1 Bool,
	inner1 UInt32,
	has_drop Bool,
	drop_fn UInt32,
	has_copy Bool,
	copy_fn UInt32,
	has_eq Bool = false,
	eq_fn UInt32 = 0,
	has_hash Bool = false,
	hash_fn UInt32 = 0,
) Void {
	var raw = List[UInt8]()
	push_u32_le(raw, size)
	push_u32_le(raw, align)
	push_u32_le(raw, kind)
	push_u32_le(raw, 0)
	push_zeros(raw, 48)

	var roffs = List[UInt32]()
	var rkinds = List[UInt32]()
	var rtargets = List[UInt32]()
	var raddends = List[Int]()

	if has_inner0 {
		roffs.append(16)
		rkinds.append(CL_RELOC_DATA)
		rtargets.append(inner0)
		raddends.append(0)
	}

	if has_inner1 {
		roffs.append(24)
		rkinds.append(CL_RELOC_DATA)
		rtargets.append(inner1)
		raddends.append(0)
	}

	if has_drop {
		roffs.append(32)
		rkinds.append(CL_RELOC_FUNC)
		rtargets.append(drop_fn)
		raddends.append(0)
	}

	if has_copy {
		roffs.append(40)
		rkinds.append(CL_RELOC_FUNC)
		rtargets.append(copy_fn)
		raddends.append(0)
	}

	if has_eq {
		roffs.append(48)
		rkinds.append(CL_RELOC_FUNC)
		rtargets.append(eq_fn)
		raddends.append(0)
	}

	if has_hash {
		roffs.append(56)
		rkinds.append(CL_RELOC_FUNC)
		rtargets.append(hash_fn)
		raddends.append(0)
	}

	ms_cl_define_data(c, data_id, Bytes(raw), 64, 8, roffs, rkinds, rtargets, raddends)
}

fn declare_hook_fn(c UInt64, module MirModule, fn_idx1 UInt32) UInt32 {
	if fn_idx1 == 0 { return 0 }

	hf := module.funcs[fn_idx1.to_int() - 1]
	return ms_cl_declare_func(
		c,
		f"ms_fn_{hf.name}",
		declare_internal_sig(c, module, hf),
		CL_LOCAL,
	)
}

fn define_type_desc(
	c UInt64,
	data_id,
	size,
	align,
	kind UInt32,
	has_inner0 Bool,
	inner0 UInt32,
	has_inner1 Bool,
	inner1 UInt32,
) Void {
	define_type_desc_glue(
		c,
		data_id,
		size,
		align,
		kind,
		has_inner0,
		inner0,
		has_inner1,
		inner1,
		false,
		0,
		false,
		0,
	)
}

fn register_glue_fns(c UInt64, var dt ClDataTable, ty UInt32) Void {
	if dt.drop_fns.contains(ty) { return }

	dsig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, dsig, CL_I64, CL_EXT_NONE)

	dfid := ms_cl_declare_func(c, f".drop_ty.{ty}", dsig, CL_LOCAL)
	csig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)

	cfid := ms_cl_declare_func(c, f".copy_ty.{ty}", csig, CL_LOCAL)
	dt.drop_fns[ty] = dfid
	dt.copy_fns[ty] = cfid
	dt.glue_tys.append(ty)
}

fn register_copy_fn(c UInt64, var dt ClDataTable, ty UInt32) UInt32 {
	existing := dt.copy_fns.get(ty)
	if existing != null { return existing }

	csig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)

	cfid := ms_cl_declare_func(c, f".copy_ty.{ty}", csig, CL_LOCAL)
	dt.copy_fns[ty] = cfid
	dt.glue_tys.append(ty)
	return cfid
}

export fn type_desc_data_id(dt ClDataTable, ty UInt32) UInt32 {
	if ty == MIR_TY_STRING or ty == TY_ERROR_VAL { return dt.desc_string }
	if ty == MIR_TY_BOOL { return dt.desc_bool }
	if mir_is_bytes(ty) { return dt.desc_bytes }
	if ty == MIR_TY_FLOAT64 { return dt.desc_float }
	if ty == MIR_TY_FLOAT32 { return dt.desc_float32 }
	if ty == MIR_TY_INT8 or ty == MIR_TY_UINT8 { return dt.desc_i8 }
	if ty == MIR_TY_INT16 or ty == MIR_TY_UINT16 { return dt.desc_i16 }
	if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 { return dt.desc_i32 }
	if ty == MIR_TY_INT or ty == MIR_TY_UINT64 { return dt.desc_int }

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		idx := (ty - MIR_TY_STRUCT_BASE).to_int()
		if idx < dt.desc_structs.length() { return dt.desc_structs[idx] }
	}

	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		idx := (ty - MIR_TY_ENUM_BASE).to_int()
		if idx < dt.desc_enums.length() { return dt.desc_enums[idx] }
	}

	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		idx := (ty - MIR_TY_LIST_BASE).to_int()
		if idx < dt.desc_lists.length() { return dt.desc_lists[idx] }
	}

	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_PROMISE_BASE {
		idx := map_or_set_idx(ty)
		if idx < dt.desc_maps.length() { return dt.desc_maps[idx] }
	}

	if ty >= MIR_TY_PROMISE_BASE {
		found := dt.desc_extra.get(ty)
		if found != null { return found }
	}

	return dt.desc_int
}

export fn shape_table_data_id(dt ClDataTable, ty UInt32) UInt32 {
	return dt.shape_data.get(ty) or dt.desc_int
}

fn build_fn_name_to_idx(module MirModule) Map[String, Int] {
	var out = Map[String, Int]()

	for fi in 0..module.funcs.length() {
		f := module.funcs[fi]
		if f.is_extern or f.blocks.is_empty() { continue }

		if not out.contains(f.name) { out[f.name.clone()] = fi }
	}

	return out
}

fn declare_local_void1(c UInt64, name String) UInt32 {
	sig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	return ms_cl_declare_func(c, name, sig, CL_LOCAL)
}

fn declare_local_void2(c UInt64, name String) UInt32 {
	sig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	return ms_cl_declare_func(c, name, sig, CL_LOCAL)
}

fn declare_local_i64_1(c UInt64, name String) UInt32 {
	sig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_ret(c, sig, CL_I64, CL_EXT_NONE)
	return ms_cl_declare_func(c, name, sig, CL_LOCAL)
}

fn register_opt_eq_hash_fns(c UInt64, var dt ClDataTable, ty UInt32) Void {
	if dt.eq_fns.contains(ty) { return }

	esig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, esig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(c, esig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_ret(c, esig, CL_I8, CL_EXT_NONE)

	efid := ms_cl_declare_func(c, f".eq_ty.{ty}", esig, CL_LOCAL)
	hsig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, hsig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_ret(c, hsig, CL_I64, CL_EXT_NONE)

	hfid := ms_cl_declare_func(c, f".hash_ty.{ty}", hsig, CL_LOCAL)
	dt.eq_fns[ty] = efid
	dt.hash_fns[ty] = hfid
	dt.opt_eq_hash_tys.append(ty)
}

fn register_shape_eq_hash_fns(c UInt64, var dt ClDataTable, ty UInt32) Void {
	if dt.eq_fns.contains(ty) { return }

	esig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, esig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(c, esig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_ret(c, esig, CL_I8, CL_EXT_NONE)

	efid := ms_cl_declare_func(c, f".eq_ty.{ty}", esig, CL_LOCAL)
	hsig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, hsig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_ret(c, hsig, CL_I64, CL_EXT_NONE)

	hfid := ms_cl_declare_func(c, f".hash_ty.{ty}", hsig, CL_LOCAL)
	dt.eq_fns[ty] = efid
	dt.hash_fns[ty] = hfid
	dt.shape_eq_hash_tys.append(ty)
}

fn ensure_extra_desc(c UInt64, module MirModule, var dt ClDataTable, ty UInt32) Void {
	if ty < MIR_TY_PROMISE_BASE { return }
	if dt.desc_extra.contains(ty) { return }

	lay := type_layout(module, ty)
	did := ms_cl_declare_data(c, f".desc_ty.{ty}", CL_LOCAL, false, false)
	dt.desc_extra[ty] = did

	if (
		ty >= MIR_TY_FN_BASE
		and ty < MIR_TY_RESULT_BASE
		and dt.fn_name_to_idx.contains("__fn_slot_drop")
	) {
		dfid := declare_local_void1(c, "ms_fn___fn_slot_drop")
		cfid := register_copy_fn(c, dt, ty)
		define_type_desc_glue(
			c,
			did,
			lay.size,
			lay.align,
			10,
			false,
			0,
			false,
			0,
			true,
			dfid,
			true,
			cfid,
		)
	} else if ty >= MIR_TY_NULLABLE_BASE {
		inner := ty - MIR_TY_NULLABLE_BASE
		if inner >= MIR_TY_PROMISE_BASE {
			ensure_extra_desc(c, module, dt, inner)
		}
		register_opt_eq_hash_fns(c, dt, ty)

		efid := dt.eq_fns.get(ty) or 0
		hfid := dt.hash_fns.get(ty) or 0

		if type_needs_drop(module, ty) {
			register_glue_fns(c, dt, ty)

			dfid := dt.drop_fns.get(ty) or 0
			cfid := dt.copy_fns.get(ty) or 0
			define_type_desc_glue(
				c,
				did,
				lay.size,
				lay.align,
				10,
				false,
				0,
				false,
				0,
				true,
				dfid,
				true,
				cfid,
				true,
				efid,
				true,
				hfid,
			)
		} else {
			define_type_desc_glue(
				c,
				did,
				lay.size,
				lay.align,
				6,
				false,
				0,
				false,
				0,
				false,
				0,
				false,
				0,
				true,
				efid,
				true,
				hfid,
			)
		}
	} else if ty >= MIR_TY_RESULT_BASE and type_needs_drop(module, ty) {
		register_glue_fns(c, dt, ty)

		dfid := dt.drop_fns.get(ty) or 0
		cfid := dt.copy_fns.get(ty) or 0
		define_type_desc_glue(
			c,
			did,
			lay.size,
			lay.align,
			10,
			false,
			0,
			false,
			0,
			true,
			dfid,
			true,
			cfid,
		)
	} else {
		define_type_desc(c, did, lay.size, lay.align, 6, false, 0, false, 0)
	}
}

// The wrapper that calls default function `thunk` for a shape table member and stores
// its result. A table repeats the members of the tables nested in it, so each default
// function gets one wrapper for the whole module.
fn shape_default_wrapper(
	c UInt64,
	var dt ClDataTable,
	sb ShapeBuild,
	mi,
	thunk Int,
) UInt32 {
	target := (thunk - 1).to_uint32() or 0
	existing := dt.shape_default_fns.get(target)
	if existing != null { return existing }

	dsig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, dsig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(c, dsig, CL_I64, CL_EXT_NONE)

	wfid := ms_cl_declare_func(c, f".shape_default.{target}", dsig, CL_LOCAL)
	dt.shape_default_fns[target] = wfid
	dt.shape_defaults.append(
		ClShapeDefault(wfid, target, sb.types[sb.members[mi].shape])
	)
	return wfid
}

export fn emit_static_data(c UInt64, module MirModule) ClDataTable {
	empty_u32 List[UInt32] := []
	empty_i64 List[Int] := []
	empty_bytes := "".view_bytes()
	var dt = ClDataTable(
		str_data: Map[String, UInt32](),
		list_data: Map[String, UInt32](),
		nl_bytes_id: 0,
		nl_str_id: 0,
		err_prefix_id: 0,
		err_nl_id: 0,
		desc_int: 0,
		desc_bool: 0,
		desc_string: 0,
		desc_bytes: 0,
		desc_float: 0,
		desc_float32: 0,
		desc_i8: 0,
		desc_i16: 0,
		desc_i32: 0,
		desc_structs: [],
		desc_enums: [],
		desc_lists: [],
		desc_maps: [],
		desc_extra: Map[UInt32, UInt32](),
		drop_fns: Map[UInt32, UInt32](),
		copy_fns: Map[UInt32, UInt32](),
		glue_tys: [],
		vtables: [],
		vtable_map: Map[String, UInt32](),
		shape_data: Map[UInt32, UInt32](),
		fn_name_to_idx: build_fn_name_to_idx(module),
	)

	if module.uses_runtime {
		// Runtime newline & error strings
		nl_raw := "\n".view_bytes()
		dt.nl_bytes_id = ms_cl_declare_data(c, ".ms_nl_bytes", CL_LOCAL, false, false)
		ms_cl_define_data(
			c,
			dt.nl_bytes_id,
			nl_raw,
			1,
			1,
			empty_u32,
			empty_u32,
			empty_u32,
			empty_i64,
		)
		dt.nl_str_id = ms_cl_declare_data(c, ".ms_nl", CL_LOCAL, false, false)

		var nl_hdr = List[UInt8]()
		push_zeros(nl_hdr, 8)

		// Little-endian (STATIC_STR_TAG | 1) = 0x8000000000000001
		nl_hdr.append(1)
		push_zeros(nl_hdr, 6)
		nl_hdr.append(128)

		var nl_offs = List[UInt32]()
		nl_offs.append(0)

		nl_kinds List[UInt32] := [CL_RELOC_DATA]
		nl_targets List[UInt32] := [dt.nl_bytes_id]
		nl_addends List[Int] := [0]
		ms_cl_define_data(
			c,
			dt.nl_str_id,
			Bytes(nl_hdr),
			16,
			8,
			nl_offs,
			nl_kinds,
			nl_targets,
			nl_addends,
		)
		dt.err_prefix_id = ms_cl_declare_data(
			c,
			".ms_err_prefix",
			CL_LOCAL,
			false,
			false,
		)
		ms_cl_define_data(
			c,
			dt.err_prefix_id,
			"error: ".view_bytes(),
			7,
			1,
			empty_u32,
			empty_u32,
			empty_u32,
			empty_i64,
		)
		dt.err_nl_id = ms_cl_declare_data(c, ".ms_err_nl", CL_LOCAL, false, false)
		ms_cl_define_data(
			c,
			dt.err_nl_id,
			nl_raw,
			1,
			1,
			empty_u32,
			empty_u32,
			empty_u32,
			empty_i64,
		)

		// Builtin imported type descriptors
		dt.desc_int = ms_cl_declare_data(c, "msrt_desc_int", CL_IMPORT, false, false)
		dt.desc_bool = ms_cl_declare_data(c, "msrt_desc_bool", CL_IMPORT, false, false)
		dt.desc_string = ms_cl_declare_data(
			c,
			"msrt_desc_string",
			CL_IMPORT,
			false,
			false,
		)
		dt.desc_bytes = ms_cl_declare_data(
			c,
			"msrt_desc_bytes",
			CL_IMPORT,
			false,
			false,
		)
		dt.desc_float = ms_cl_declare_data(
			c,
			"msrt_desc_float",
			CL_IMPORT,
			false,
			false,
		)
		dt.desc_float32 = ms_cl_declare_data(
			c,
			"msrt_desc_float32",
			CL_IMPORT,
			false,
			false,
		)

		// Local POD type descriptors
		dt.desc_i8 = ms_cl_declare_data(c, ".desc_i8", CL_LOCAL, false, false)
		define_type_desc(c, dt.desc_i8, 1, 1, 6, false, 0, false, 0)
		dt.desc_i16 = ms_cl_declare_data(c, ".desc_i16", CL_LOCAL, false, false)
		define_type_desc(c, dt.desc_i16, 2, 2, 6, false, 0, false, 0)
		dt.desc_i32 = ms_cl_declare_data(c, ".desc_i32", CL_LOCAL, false, false)
		define_type_desc(c, dt.desc_i32, 4, 4, 6, false, 0, false, 0)

		for si in 0..module.structs.length() {
			st := module.structs[si]
			did := ms_cl_declare_data(c, f".desc_struct.{si}", CL_LOCAL, false, false)
			dt.desc_structs.append(did)

			lay := type_layout(module, MIR_TY_STRUCT_BASE + (si.to_uint32() or 0))
			sz UInt32 := if st.is_iface { 16 } else { lay.size }
			al UInt32 := if st.is_iface { 8 } else { lay.align }

			if st.is_iface {
				idrop := f"__iface_drop_{si}"
				icopy := f"__iface_copy_{si}"

				if (
					dt.fn_name_to_idx.contains(idrop)
					and dt.fn_name_to_idx.contains(icopy)
				) {
					dfid := declare_local_void1(c, f"ms_fn_{idrop}")
					cfid := declare_local_void2(c, f"ms_fn_{icopy}")
					define_type_desc_glue(
						c,
						did,
						16,
						8,
						10,
						false,
						0,
						false,
						0,
						true,
						dfid,
						true,
						cfid,
					)
				} else {
					define_type_desc(c, did, 16, 8, 6, false, 0, false, 0)
				}
			} else if st.is_foreign {
				// A C pointer: copied as plain bytes, never dropped.
				define_type_desc(c, did, 8, 8, 6, false, 0, false, 0)
			} else if st.is_word {
				sty := MIR_TY_STRUCT_BASE + (si.to_uint32() or 0)
				if st.eq_hook_fn == 0 or st.hash_hook_fn == 0 {
					register_shape_eq_hash_fns(c, dt, sty)
				}

				eq_fid := if st.eq_hook_fn != 0 {
					declare_hook_fn(c, module, st.eq_hook_fn)
				} else {
					dt.eq_fns.get(sty) or 0
				}
				hash_fid := if st.hash_hook_fn != 0 {
					declare_hook_fn(c, module, st.hash_hook_fn)
				} else {
					dt.hash_fns.get(sty) or 0
				}
				define_type_desc_glue(
					c,
					did,
					sz,
					al,
					5,
					false,
					0,
					false,
					0,
					false,
					0,
					false,
					0,
					true,
					eq_fid,
					true,
					hash_fid,
				)
			} else {
				has_eq := st.eq_hook_fn != 0
				eq_fid := declare_hook_fn(c, module, st.eq_hook_fn)
				has_hash := st.hash_hook_fn != 0
				hash_fid := declare_hook_fn(c, module, st.hash_hook_fn)

				if struct_needs_drop(module, si) {
					sty := MIR_TY_STRUCT_BASE + (si.to_uint32() or 0)
					register_glue_fns(c, dt, sty)
					if not has_eq or not has_hash {
						register_shape_eq_hash_fns(c, dt, sty)
					}

					dfid := dt.drop_fns.get(sty) or 0
					cfid := dt.copy_fns.get(sty) or 0
					efid := if has_eq {
						eq_fid
					} else {
						dt.eq_fns.get(sty) or 0
					}
					hfid := if has_hash {
						hash_fid
					} else {
						dt.hash_fns.get(sty) or 0
					}
					define_type_desc_glue(
						c,
						did,
						sz,
						al,
						10,
						false,
						0,
						false,
						0,
						true,
						dfid,
						true,
						cfid,
						true,
						efid,
						true,
						hfid,
					)
				} else {
					define_type_desc_glue(
						c,
						did,
						sz,
						al,
						6,
						false,
						0,
						false,
						0,
						false,
						0,
						false,
						0,
						has_eq,
						eq_fid,
						has_hash,
						hash_fid,
					)
				}
			}
		}

		for ei in 0..module.enums.length() {
			did := ms_cl_declare_data(c, f".desc_enum.{ei}", CL_LOCAL, false, false)
			dt.desc_enums.append(did)

			en := module.enums[ei]
			ety := MIR_TY_ENUM_BASE + (ei.to_uint32() or 0)
			lay := type_layout(module, ety)
			has_eq := en.eq_hook_fn != 0
			eq_fid := declare_hook_fn(c, module, en.eq_hook_fn)
			has_hash := en.hash_hook_fn != 0
			hash_fid := declare_hook_fn(c, module, en.hash_hook_fn)

			if enum_needs_drop(module, ei) {
				register_glue_fns(c, dt, ety)
				if not has_eq or not has_hash {
					register_shape_eq_hash_fns(c, dt, ety)
				}

				dfid := dt.drop_fns.get(ety) or 0
				cfid := dt.copy_fns.get(ety) or 0
				efid := if has_eq {
					eq_fid
				} else {
					dt.eq_fns.get(ety) or 0
				}
				hfid := if has_hash {
					hash_fid
				} else {
					dt.hash_fns.get(ety) or 0
				}
				define_type_desc_glue(
					c,
					did,
					lay.size,
					lay.align,
					10,
					false,
					0,
					false,
					0,
					true,
					dfid,
					true,
					cfid,
					true,
					efid,
					true,
					hfid,
				)
			} else {
				define_type_desc_glue(
					c,
					did,
					lay.size,
					lay.align,
					6,
					false,
					0,
					false,
					0,
					false,
					0,
					false,
					0,
					has_eq,
					eq_fid,
					has_hash,
					hash_fid,
				)
			}
		}

		// Emit descriptors for Nullable, Result, and Promise types used in
		// collections, aggregates, promises, drops, or value copies.
		for ty in module.list_elems {
			ensure_extra_desc(c, module, dt, ty)
		}
		for ty in module.map_keys {
			ensure_extra_desc(c, module, dt, ty)
		}
		for ty in module.map_vals {
			ensure_extra_desc(c, module, dt, ty)
		}
		for st in module.structs {
			for ft in st.field_types {
				ensure_extra_desc(c, module, dt, ft)
			}
		}
		for en in module.enums {
			for ft in en.flat_field_types {
				ensure_extra_desc(c, module, dt, ft)
			}
		}
		for pi in 0..module.promise_inners.length() {
			ensure_extra_desc(
				c,
				module,
				dt,
				MIR_TY_PROMISE_BASE + (pi.to_uint32() or 0),
			)
		}

		for f in module.funcs {
			for i in 0..f.ops.length() {
				if f.ops[i] == MOP_DROP or f.ops[i] == MOP_VALUE_COPY {
					ensure_extra_desc(c, module, dt, f.tys[i])
				} else if (f.ops[i] == MOP_ENV_CLONE or f.ops[i] == MOP_BOX_COPY_DEEP) {
					ensure_extra_desc(c, module, dt, f.b[i])
				}
			}
		}

		// Declare list/map descriptors first so nested lists/maps can reference each
		// other
		for li in 0..module.list_elems.length() {
			dt.desc_lists.append(
				ms_cl_declare_data(
					c,
					f".desc_list.{li}",
					CL_LOCAL,
					false,
					false,
				)
			)
		}
		for mi in 0..module.map_keys.length() {
			dt.desc_maps.append(
				ms_cl_declare_data(
					c,
					f".desc_map.{mi}",
					CL_LOCAL,
					false,
					false,
				)
			)
		}

		for li in 0..module.list_elems.length() {
			ed := type_desc_data_id(dt, module.list_elems[li])
			define_type_desc(c, dt.desc_lists[li], 24, 8, 7, true, ed, false, 0)
		}

		for mi in 0..module.map_keys.length() {
			kd := type_desc_data_id(dt, module.map_keys[mi])
			vd := type_desc_data_id(dt, module.map_vals[mi])
			define_type_desc(c, dt.desc_maps[mi], 56, 8, 8, true, kd, true, vd)
		}

		// String literal byte blobs
		for f_idx in 0..module.funcs.length() {
			f := module.funcs[f_idx]

			for s_idx in 0..f.strings.length() {
				s := f.strings[s_idx]
				raw := s.view_bytes()
				n := raw.length().to_uint32() or 0
				did := ms_cl_declare_data(
					c,
					f".str.{f_idx}.{s_idx}",
					CL_LOCAL,
					false,
					false,
				)

				if n == 0 {
					ms_cl_define_data(
						c,
						did,
						empty_bytes,
						1,
						1,
						empty_u32,
						empty_u32,
						empty_u32,
						empty_i64,
					)
				} else {
					ms_cl_define_data(
						c,
						did,
						raw,
						n,
						1,
						empty_u32,
						empty_u32,
						empty_u32,
						empty_i64,
					)
				}

				dt.str_data[f"{f_idx}_{s_idx}"] = did
			}

			for k in 0..f.list_consts.length() {
				var raw = List[UInt8]()
				for v in f.list_consts[k] {
					push_i64_le(raw, v)
				}

				size := raw.length().to_uint32() or 0
				did := ms_cl_declare_data(c, f".lc.{f_idx}.{k}", CL_LOCAL, false, false)
				ms_cl_define_data(
					c,
					did,
					Bytes(raw),
					size,
					8,
					empty_u32,
					empty_u32,
					empty_u32,
					empty_i64,
				)
				dt.list_data[f"{f_idx}_{k}"] = did
			}
		}
	}

	// Interface vtables & thunk declarations
	for f in module.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		for i in 0..f.ops.length() {
			if f.ops[i] != MOP_IFACE_BOX { continue }

			cty := f.tys[f.a[i].to_int()]
			isid := f.b[i]
			key := f"{cty}_{isid}"
			if dt.vtable_map.contains(key) { continue }

			iface := module.structs[isid.to_int()]
			var thunk_ids = List[UInt32]()
			var roffs = List[UInt32]()
			var rkinds = List[UInt32]()
			var rtargets = List[UInt32]()
			var raddends = List[Int]()

			for mi in 0..iface.iface_methods.length() {
				mf := module.funcs[iface.iface_methods[mi].to_int()]
				tsig := declare_thunk_sig(c, module, mf)
				tfn := ms_cl_declare_func(
					c,
					f".thunk.{cty}.{isid}.{mi}",
					tsig,
					CL_LOCAL,
				)
				thunk_ids.append(tfn)
				roffs.append((mi * 8).to_uint32() or 0)
				rkinds.append(CL_RELOC_FUNC)
				rtargets.append(tfn)
				raddends.append(0)
			}

			nm := iface.iface_methods.length()
			drop_name := f"__idrop_{cty}"
			copy_name := f"__icopy_{cty}"
			bcopy_name := f"__ibcopy_{cty}"

			if dt.fn_name_to_idx.contains(drop_name) {
				dfid := declare_local_void1(c, f"ms_fn_{drop_name}")
				roffs.append((nm * 8).to_uint32() or 0)
				rkinds.append(CL_RELOC_FUNC)
				rtargets.append(dfid)
				raddends.append(0)
			}

			if dt.fn_name_to_idx.contains(copy_name) {
				cfid := declare_local_i64_1(c, f"ms_fn_{copy_name}")
				roffs.append(((nm + 1) * 8).to_uint32() or 0)
				rkinds.append(CL_RELOC_FUNC)
				rtargets.append(cfid)
				raddends.append(0)
			}

			if dt.fn_name_to_idx.contains(bcopy_name) {
				bfid := declare_local_i64_1(c, f"ms_fn_{bcopy_name}")
				roffs.append(((nm + 2) * 8).to_uint32() or 0)
				rkinds.append(CL_RELOC_FUNC)
				rtargets.append(bfid)
				raddends.append(0)
			}

			text_name := f"__itext_{cty}"

			if dt.fn_name_to_idx.contains(text_name) {
				tfid := declare_local_void2(c, f"ms_fn_{text_name}")
				roffs.append(((nm + 3) * 8).to_uint32() or 0)
				rkinds.append(CL_RELOC_FUNC)
				rtargets.append(tfid)
				raddends.append(0)
			}

			vlen UInt32 := ((nm + 4) * 8).to_uint32() or 32
			vid := ms_cl_declare_data(
				c,
				f".vtable.{cty}.{isid}",
				CL_LOCAL,
				false,
				false,
			)
			ms_cl_define_data(
				c,
				vid,
				empty_bytes,
				vlen,
				8,
				roffs,
				rkinds,
				rtargets,
				raddends,
			)
			dt.vtable_map[key] = vid
			dt.vtables.append(ClIfaceVtable(cty, isid, vid, thunk_ids))
		}
	}

	// Shape tables for `NS_SHAPE` extern calls (`msstd_json_stringify`,
	// `msstd_json_decode`) and shape-based `MsTypeDesc.eq`/`hash` thunks.
	var shape_tys = List[UInt32]()

	for f in module.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		for i in 0..f.ops.length() {
			if f.ops[i] != MOP_CALL { continue }

			callee := module.funcs[f.a[i].to_int()]
			if not callee.is_extern { continue }

			kinds := described_kinds(module, callee.name)
			if not kinds.contains(
				NS_SHAPE
			) { continue }

			addr_idx := shape_addr_in_param(kinds)
			st := if addr_idx >= 0 and addr_idx < callee.param_count.to_int() {
				callee.local_types[addr_idx]
			} else {
				described_type(module, false, MIR_TY_VOID, f.tys[i])
			}
			shape_tys.append(st)
		}
	}

	shape_tys.extend(dt.shape_eq_hash_tys)

	for st in shape_tys {
		if dt.shape_data.contains(st) { continue }

		var sb = ShapeBuild()
		root := shape_of(module, sb, st)
		img_ints := image_bytes(sb, root)
		img_raw := img_ints.map(v => int_to_u8(v))
		img_id := ms_cl_declare_data(c, f".shape.image.{st}", CL_LOCAL, false, false)
		img_len := img_raw.length().to_uint32() or 0
		ms_cl_define_data(
			c,
			img_id,
			Bytes(img_raw),
			img_len,
			8,
			empty_u32,
			empty_u32,
			empty_u32,
			empty_i64,
		)

		var h_roffs = List[UInt32]()
		var h_rkinds = List[UInt32]()
		var h_rtargets = List[UInt32]()
		var h_raddends = List[Int]()

		for at in 0..sb.shapes.length() {
			t := sb.types[at]

			if wants_descriptor(sb, at) and not is_scalar_kind(sb.shapes[at].kind) {
				if t >= MIR_TY_NULLABLE_BASE {
					ensure_extra_desc(c, module, dt, t)
					h_roffs.append((at * 40).to_uint32() or 0)
					h_rkinds.append(CL_RELOC_DATA)
					h_rtargets.append(type_desc_data_id(dt, t))
					h_raddends.append(0)
				} else if (
					sb.shapes[at].kind == SK_LIST
					or sb.shapes[at].kind == SK_MAP
					or sb.shapes[at].kind == SK_SET
					or sb.shapes[at].kind == SK_RECORD
					or sb.shapes[at].kind == SK_ALTERNATIVE
				) {
					h_roffs.append((at * 40).to_uint32() or 0)
					h_rkinds.append(CL_RELOC_DATA)
					h_rtargets.append(type_desc_data_id(dt, t))
					h_raddends.append(0)
				}
			}

			th := shape_text_hook(module, t)

			if th != 0 {
				tf := module.funcs[th.to_int() - 1]
				tsig := declare_internal_sig(c, module, tf)
				tfid := ms_cl_declare_func(c, f"ms_fn_{tf.name}", tsig, CL_LOCAL)
				h_roffs.append((at * 40 + 8).to_uint32() or 0)
				h_rkinds.append(CL_RELOC_FUNC)
				h_rtargets.append(tfid)
				h_raddends.append(0)
			}

			jh := shape_json_hook(module, t)

			if jh != 0 {
				jf := module.funcs[jh.to_int() - 1]
				jsig := declare_internal_sig(c, module, jf)
				jfid := ms_cl_declare_func(c, f"ms_fn_{jf.name}", jsig, CL_LOCAL)
				h_roffs.append((at * 40 + 16).to_uint32() or 0)
				h_rkinds.append(CL_RELOC_FUNC)
				h_rtargets.append(jfid)
				h_raddends.append(0)
			}

			if (sb.shapes[at].flags / 16) % 2 == 1 {
				var cfid = dt.tree_ctor_fns.get(t) or 0

				if not dt.tree_ctor_fns.contains(t) {
					csig := ms_cl_sig_new(c)
					ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
					ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
					ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
					ms_cl_sig_ret(c, csig, CL_I64, CL_EXT_NONE)
					cfid = ms_cl_declare_func(c, f".json_tree_ctor.{t}", csig, CL_LOCAL)
					dt.tree_ctor_fns[t] = cfid
				}

				h_roffs.append((at * 40 + 32).to_uint32() or 0)
				h_rkinds.append(CL_RELOC_FUNC)
				h_rtargets.append(cfid)
				h_raddends.append(0)
			}
		}

		hooks_len UInt32 := (sb.shapes.length() * 40).to_uint32() or 40
		hooks_id := ms_cl_declare_data(c, f".shape.hooks.{st}", CL_LOCAL, false, false)
		ms_cl_define_data(
			c,
			hooks_id,
			empty_bytes,
			hooks_len,
			8,
			h_roffs,
			h_rkinds,
			h_rtargets,
			h_raddends,
		)

		var d_roffs = List[UInt32]()
		var d_rkinds = List[UInt32]()
		var d_rtargets = List[UInt32]()
		var d_raddends = List[Int]()
		var has_defaults = false

		for mi in 0..sb.members.length() {
			thunk := sb.members[mi].thunk
			if thunk == 0 { continue }

			has_defaults = true

			wfid := shape_default_wrapper(c, dt, sb, mi, thunk)
			d_roffs.append((mi * 8).to_uint32() or 0)
			d_rkinds.append(CL_RELOC_FUNC)
			d_rtargets.append(wfid)
			d_raddends.append(0)
		}

		var t_roffs = List[UInt32]()
		var t_rkinds = List[UInt32]()
		var t_rtargets = List[UInt32]()
		var t_raddends = List[Int]()
		t_roffs.append(0)
		t_rkinds.append(CL_RELOC_DATA)
		t_rtargets.append(img_id)
		t_raddends.append(0)
		t_roffs.append(8)
		t_rkinds.append(CL_RELOC_DATA)
		t_rtargets.append(hooks_id)
		t_raddends.append(0)

		if has_defaults {
			defs_id := ms_cl_declare_data(
				c,
				f".shape.defaults.{st}",
				CL_LOCAL,
				false,
				false,
			)
			ms_cl_define_data(
				c,
				defs_id,
				empty_bytes,
				(sb.members.length() * 8).to_uint32() or 0,
				8,
				d_roffs,
				d_rkinds,
				d_rtargets,
				d_raddends,
			)
			t_roffs.append(16)
			t_rkinds.append(CL_RELOC_DATA)
			t_rtargets.append(defs_id)
			t_raddends.append(0)
		}

		tbl_id := ms_cl_declare_data(c, f".shape.{st}", CL_LOCAL, false, false)
		ms_cl_define_data(
			c,
			tbl_id,
			empty_bytes,
			24,
			8,
			t_roffs,
			t_rkinds,
			t_rtargets,
			t_raddends,
		)
		dt.shape_data[st] = tbl_id
	}

	if not dt.tree_ctor_fns.is_empty() {
		tsig := ms_cl_sig_new(c)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I8, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I8, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I8, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_ret(c, tsig, CL_I8, CL_EXT_NONE)
		dt.json_parse_tree_fn = ms_cl_declare_func(
			c,
			"msstd_json_parse_tree",
			tsig,
			CL_IMPORT,
		)
	}

	return dt
}

fn empty_cl_data_table() ClDataTable => ClDataTable(
	str_data: Map[String, UInt32](),
	list_data: Map[String, UInt32](),
	nl_bytes_id: 0,
	nl_str_id: 0,
	err_prefix_id: 0,
	err_nl_id: 0,
	desc_int: 0,
	desc_bool: 0,
	desc_string: 0,
	desc_bytes: 0,
	desc_float: 0,
	desc_float32: 0,
	desc_i8: 0,
	desc_i16: 0,
	desc_i32: 0,
	desc_structs: [],
	desc_enums: [],
	desc_lists: [],
	desc_maps: [],
	desc_extra: Map[UInt32, UInt32](),
	drop_fns: Map[UInt32, UInt32](),
	copy_fns: Map[UInt32, UInt32](),
	glue_tys: [],
	vtables: [],
	vtable_map: Map[String, UInt32](),
	shape_data: Map[UInt32, UInt32](),
)

fn plan_fn_sym(plan MirCguPlan, name String) String {
	return cgu_fn_symbol_by_name(plan, name) or f"ms_fn_{name}"
}

fn declare_import_void1(c UInt64, name String) UInt32 {
	sig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	return ms_cl_declare_func(c, name, sig, CL_IMPORT)
}

fn declare_import_void2(c UInt64, name String) UInt32 {
	sig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	return ms_cl_declare_func(c, name, sig, CL_IMPORT)
}

fn declare_import_i64_1(c UInt64, name String) UInt32 {
	sig := ms_cl_sig_new(c)
	ms_cl_sig_param(c, sig, CL_I64, CL_EXT_NONE)
	ms_cl_sig_ret(c, sig, CL_I64, CL_EXT_NONE)
	return ms_cl_declare_func(c, name, sig, CL_IMPORT)
}

fn has_boxed_vtable(module MirModule, cty, isid UInt32) Bool {
	for f in module.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		for i in 0..f.ops.length() {
			if (
				f.ops[i] == MOP_IFACE_BOX
				and f.tys[f.a[i].to_int()] == cty
				and f.b[i] == isid
			) {
				return true
			}
		}
	}

	return false
}

fn declare_import_hook_fn(
	c UInt64,
	module MirModule,
	plan MirCguPlan,
	fn_idx1 UInt32,
) UInt32 {
	if fn_idx1 == 0 { return 0 }

	idx := fn_idx1.to_int() - 1
	hf := module.funcs[idx]
	sym := plan.fn_symbols[idx]
	return ms_cl_declare_func(c, sym, declare_internal_sig(c, module, hf), CL_IMPORT)
}

fn ensure_extra_desc_common(
	c UInt64,
	module MirModule,
	plan MirCguPlan,
	var dt ClDataTable,
	var defined_tds Map[String, UInt32],
	ty UInt32,
) Void {
	if ty < MIR_TY_PROMISE_BASE { return }
	if dt.desc_extra.contains(ty) { return }

	sym := cgu_type_desc_sym(module, plan, ty)
	existing := defined_tds.get(sym)

	if existing != null {
		dt.desc_extra[ty] = existing
		return
	}

	lay := type_layout(module, ty)
	did := ms_cl_declare_data(c, sym, CL_EXPORT, false, false)
	defined_tds[sym] = did
	dt.desc_extra[ty] = did

	if (
		ty >= MIR_TY_FN_BASE
		and ty < MIR_TY_RESULT_BASE
		and dt.fn_name_to_idx.contains("__fn_slot_drop")
	) {
		dfid := declare_import_void1(c, plan_fn_sym(plan, "__fn_slot_drop"))
		cfid := register_copy_fn(c, dt, ty)
		define_type_desc_glue(
			c,
			did,
			lay.size,
			lay.align,
			10,
			false,
			0,
			false,
			0,
			true,
			dfid,
			true,
			cfid,
		)
	} else if ty >= MIR_TY_NULLABLE_BASE {
		inner := ty - MIR_TY_NULLABLE_BASE
		if inner >= MIR_TY_PROMISE_BASE {
			ensure_extra_desc_common(c, module, plan, dt, defined_tds, inner)
		}
		register_opt_eq_hash_fns(c, dt, ty)

		efid := dt.eq_fns.get(ty) or 0
		hfid := dt.hash_fns.get(ty) or 0

		if type_needs_drop(module, ty) {
			register_glue_fns(c, dt, ty)

			dfid := dt.drop_fns.get(ty) or 0
			cfid := dt.copy_fns.get(ty) or 0
			define_type_desc_glue(
				c,
				did,
				lay.size,
				lay.align,
				10,
				false,
				0,
				false,
				0,
				true,
				dfid,
				true,
				cfid,
				true,
				efid,
				true,
				hfid,
			)
		} else {
			define_type_desc_glue(
				c,
				did,
				lay.size,
				lay.align,
				6,
				false,
				0,
				false,
				0,
				false,
				0,
				false,
				0,
				true,
				efid,
				true,
				hfid,
			)
		}
	} else if ty >= MIR_TY_RESULT_BASE {
		ok_t := mir_result_ok(module, ty)
		err_t := mir_result_err(module, ty)
		if ok_t >= MIR_TY_PROMISE_BASE {
			ensure_extra_desc_common(c, module, plan, dt, defined_tds, ok_t)
		}
		if err_t >= MIR_TY_PROMISE_BASE {
			ensure_extra_desc_common(c, module, plan, dt, defined_tds, err_t)
		}

		if type_needs_drop(module, ty) {
			register_glue_fns(c, dt, ty)

			dfid := dt.drop_fns.get(ty) or 0
			cfid := dt.copy_fns.get(ty) or 0
			define_type_desc_glue(
				c,
				did,
				lay.size,
				lay.align,
				10,
				false,
				0,
				false,
				0,
				true,
				dfid,
				true,
				cfid,
			)
		} else {
			define_type_desc(c, did, lay.size, lay.align, 6, false, 0, false, 0)
		}
	} else {
		define_type_desc(c, did, lay.size, lay.align, 6, false, 0, false, 0)
	}
}

// Emits static data for the multi-CGU `__ms_common` object: exported canonical type
// descriptors (`ms_td_*`), exported interface vtables (`ms_vt_*`), exported shape
// tables (`ms_sh_*`), and local error strings.
export fn emit_static_data_common(
	c UInt64,
	module MirModule,
	plan MirCguPlan,
) ClDataTable {
	empty_u32 List[UInt32] := []
	empty_i64 List[Int] := []
	empty_bytes := "".view_bytes()
	var dt = empty_cl_data_table()
	dt.fn_name_to_idx = plan.fn_name_to_idx.clone()

	var defined_tds = Map[String, UInt32]()

	if module.uses_runtime {
		nl_raw := "\n".view_bytes()
		dt.err_prefix_id = ms_cl_declare_data(
			c,
			".ms_err_prefix",
			CL_LOCAL,
			false,
			false,
		)
		ms_cl_define_data(
			c,
			dt.err_prefix_id,
			"error: ".view_bytes(),
			7,
			1,
			empty_u32,
			empty_u32,
			empty_u32,
			empty_i64,
		)
		dt.err_nl_id = ms_cl_declare_data(c, ".ms_err_nl", CL_LOCAL, false, false)
		ms_cl_define_data(
			c,
			dt.err_nl_id,
			nl_raw,
			1,
			1,
			empty_u32,
			empty_u32,
			empty_u32,
			empty_i64,
		)
		dt.desc_int = ms_cl_declare_data(c, "msrt_desc_int", CL_IMPORT, false, false)
		dt.desc_bool = ms_cl_declare_data(c, "msrt_desc_bool", CL_IMPORT, false, false)
		dt.desc_string = ms_cl_declare_data(
			c,
			"msrt_desc_string",
			CL_IMPORT,
			false,
			false,
		)
		dt.desc_bytes = ms_cl_declare_data(
			c,
			"msrt_desc_bytes",
			CL_IMPORT,
			false,
			false,
		)
		dt.desc_float = ms_cl_declare_data(
			c,
			"msrt_desc_float",
			CL_IMPORT,
			false,
			false,
		)
		dt.desc_float32 = ms_cl_declare_data(
			c,
			"msrt_desc_float32",
			CL_IMPORT,
			false,
			false,
		)
		dt.desc_i8 = ms_cl_declare_data(c, "ms_td_i8", CL_EXPORT, false, false)
		define_type_desc(c, dt.desc_i8, 1, 1, 6, false, 0, false, 0)
		defined_tds["ms_td_i8"] = dt.desc_i8
		dt.desc_i16 = ms_cl_declare_data(c, "ms_td_i16", CL_EXPORT, false, false)
		define_type_desc(c, dt.desc_i16, 2, 2, 6, false, 0, false, 0)
		defined_tds["ms_td_i16"] = dt.desc_i16
		dt.desc_i32 = ms_cl_declare_data(c, "ms_td_i32", CL_EXPORT, false, false)
		define_type_desc(c, dt.desc_i32, 4, 4, 6, false, 0, false, 0)
		defined_tds["ms_td_i32"] = dt.desc_i32

		for si in 0..module.structs.length() {
			st := module.structs[si]
			sty := MIR_TY_STRUCT_BASE + (si.to_uint32() or 0)
			sym := cgu_type_desc_sym(module, plan, sty)
			existing := defined_tds.get(sym)

			if existing != null {
				dt.desc_structs.append(existing)
				continue
			}

			did := ms_cl_declare_data(c, sym, CL_EXPORT, false, false)
			defined_tds[sym] = did
			dt.desc_structs.append(did)

			lay := type_layout(module, sty)
			sz UInt32 := if st.is_iface { 16 } else { lay.size }
			al UInt32 := if st.is_iface { 8 } else { lay.align }

			if st.is_iface {
				idrop := f"__iface_drop_{si}"
				icopy := f"__iface_copy_{si}"

				if (
					dt.fn_name_to_idx.contains(idrop)
					and dt.fn_name_to_idx.contains(icopy)
				) {
					dfid := declare_import_void1(c, plan_fn_sym(plan, idrop))
					cfid := declare_import_void2(c, plan_fn_sym(plan, icopy))
					define_type_desc_glue(
						c,
						did,
						16,
						8,
						10,
						false,
						0,
						false,
						0,
						true,
						dfid,
						true,
						cfid,
					)
				} else {
					define_type_desc(c, did, 16, 8, 6, false, 0, false, 0)
				}
			} else if st.is_foreign {
				define_type_desc(c, did, 8, 8, 6, false, 0, false, 0)
			} else if st.is_word {
				if st.eq_hook_fn == 0 or st.hash_hook_fn == 0 {
					register_shape_eq_hash_fns(c, dt, sty)
				}

				eq_fid := if st.eq_hook_fn != 0 {
					declare_import_hook_fn(c, module, plan, st.eq_hook_fn)
				} else {
					dt.eq_fns.get(sty) or 0
				}
				hash_fid := if st.hash_hook_fn != 0 {
					declare_import_hook_fn(c, module, plan, st.hash_hook_fn)
				} else {
					dt.hash_fns.get(sty) or 0
				}
				define_type_desc_glue(
					c,
					did,
					sz,
					al,
					5,
					false,
					0,
					false,
					0,
					false,
					0,
					false,
					0,
					true,
					eq_fid,
					true,
					hash_fid,
				)
			} else {
				has_eq := st.eq_hook_fn != 0
				eq_fid := declare_import_hook_fn(c, module, plan, st.eq_hook_fn)
				has_hash := st.hash_hook_fn != 0
				hash_fid := declare_import_hook_fn(c, module, plan, st.hash_hook_fn)

				if struct_needs_drop(module, si) {
					register_glue_fns(c, dt, sty)
					if not has_eq or not has_hash {
						register_shape_eq_hash_fns(c, dt, sty)
					}

					dfid := dt.drop_fns.get(sty) or 0
					cfid := dt.copy_fns.get(sty) or 0
					efid := if has_eq {
						eq_fid
					} else {
						dt.eq_fns.get(sty) or 0
					}
					hfid := if has_hash {
						hash_fid
					} else {
						dt.hash_fns.get(sty) or 0
					}
					define_type_desc_glue(
						c,
						did,
						sz,
						al,
						10,
						false,
						0,
						false,
						0,
						true,
						dfid,
						true,
						cfid,
						true,
						efid,
						true,
						hfid,
					)
				} else {
					define_type_desc_glue(
						c,
						did,
						sz,
						al,
						6,
						false,
						0,
						false,
						0,
						false,
						0,
						false,
						0,
						has_eq,
						eq_fid,
						has_hash,
						hash_fid,
					)
				}
			}
		}

		for ei in 0..module.enums.length() {
			en := module.enums[ei]
			ety := MIR_TY_ENUM_BASE + (ei.to_uint32() or 0)
			sym := cgu_type_desc_sym(module, plan, ety)
			existing := defined_tds.get(sym)

			if existing != null {
				dt.desc_enums.append(existing)
				continue
			}

			did := ms_cl_declare_data(c, sym, CL_EXPORT, false, false)
			defined_tds[sym] = did
			dt.desc_enums.append(did)

			lay := type_layout(module, ety)
			has_eq := en.eq_hook_fn != 0
			eq_fid := declare_import_hook_fn(c, module, plan, en.eq_hook_fn)
			has_hash := en.hash_hook_fn != 0
			hash_fid := declare_import_hook_fn(c, module, plan, en.hash_hook_fn)

			if enum_needs_drop(module, ei) {
				register_glue_fns(c, dt, ety)
				if not has_eq or not has_hash {
					register_shape_eq_hash_fns(c, dt, ety)
				}

				dfid := dt.drop_fns.get(ety) or 0
				cfid := dt.copy_fns.get(ety) or 0
				efid := if has_eq {
					eq_fid
				} else {
					dt.eq_fns.get(ety) or 0
				}
				hfid := if has_hash {
					hash_fid
				} else {
					dt.hash_fns.get(ety) or 0
				}
				define_type_desc_glue(
					c,
					did,
					lay.size,
					lay.align,
					10,
					false,
					0,
					false,
					0,
					true,
					dfid,
					true,
					cfid,
					true,
					efid,
					true,
					hfid,
				)
			} else {
				define_type_desc_glue(
					c,
					did,
					lay.size,
					lay.align,
					6,
					false,
					0,
					false,
					0,
					false,
					0,
					false,
					0,
					has_eq,
					eq_fid,
					has_hash,
					hash_fid,
				)
			}
		}

		for ty in module.list_elems {
			ensure_extra_desc_common(c, module, plan, dt, defined_tds, ty)
		}
		for ty in module.map_keys {
			ensure_extra_desc_common(c, module, plan, dt, defined_tds, ty)
		}
		for ty in module.map_vals {
			ensure_extra_desc_common(c, module, plan, dt, defined_tds, ty)
		}
		for st in module.structs {
			for ft in st.field_types {
				ensure_extra_desc_common(c, module, plan, dt, defined_tds, ft)
			}
		}
		for en in module.enums {
			for ft in en.flat_field_types {
				ensure_extra_desc_common(c, module, plan, dt, defined_tds, ft)
			}
		}
		for pi in 0..module.promise_inners.length() {
			ensure_extra_desc_common(
				c,
				module,
				plan,
				dt,
				defined_tds,
				MIR_TY_PROMISE_BASE + (pi.to_uint32() or 0),
			)
		}

		for f in module.funcs {
			ensure_extra_desc_common(c, module, plan, dt, defined_tds, f.ret_type)
			for lt in f.local_types {
				ensure_extra_desc_common(c, module, plan, dt, defined_tds, lt)
			}
			for ty in f.tys {
				ensure_extra_desc_common(c, module, plan, dt, defined_tds, ty)
			}
			for i in 0..f.ops.length() {
				if f.ops[i] == MOP_ENV_CLONE or f.ops[i] == MOP_BOX_COPY_DEEP {
					ensure_extra_desc_common(c, module, plan, dt, defined_tds, f.b[i])
				}
			}
		}

		var list_first = List[Bool]()

		for li in 0..module.list_elems.length() {
			sym := cgu_type_desc_sym(
				module,
				plan,
				MIR_TY_LIST_BASE + (li.to_uint32() or 0),
			)
			existing := defined_tds.get(sym)

			if existing != null {
				dt.desc_lists.append(existing)
				list_first.append(false)
			} else {
				did := ms_cl_declare_data(c, sym, CL_EXPORT, false, false)
				defined_tds[sym] = did
				dt.desc_lists.append(did)
				list_first.append(true)
			}
		}

		var map_first = List[Bool]()

		for mi in 0..module.map_keys.length() {
			sym := cgu_type_desc_sym(
				module,
				plan,
				MIR_TY_MAP_BASE + (mi.to_uint32() or 0),
			)
			existing := defined_tds.get(sym)

			if existing != null {
				dt.desc_maps.append(existing)
				map_first.append(false)
			} else {
				did := ms_cl_declare_data(c, sym, CL_EXPORT, false, false)
				defined_tds[sym] = did
				dt.desc_maps.append(did)
				map_first.append(true)
			}
		}

		for li in 0..module.list_elems.length() {
			if not list_first[li] { continue }

			ed := type_desc_data_id(dt, module.list_elems[li])
			define_type_desc(c, dt.desc_lists[li], 24, 8, 7, true, ed, false, 0)
		}

		for mi in 0..module.map_keys.length() {
			if not map_first[mi] { continue }

			kd := type_desc_data_id(dt, module.map_keys[mi])
			vd := type_desc_data_id(dt, module.map_vals[mi])
			define_type_desc(c, dt.desc_maps[mi], 56, 8, 8, true, kd, true, vd)
		}
	}

	var seen_vt = Set[String]()

	for f in module.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		for i in 0..f.ops.length() {
			if f.ops[i] != MOP_IFACE_BOX { continue }

			cty := f.tys[f.a[i].to_int()]
			isid := f.b[i]
			vt_sym := cgu_vtable_sym(module, plan, cty, isid)
			if seen_vt.contains(vt_sym) { continue }

			seen_vt.add(vt_sym.clone())

			iface := module.structs[isid.to_int()]
			var thunk_ids = List[UInt32]()
			var roffs = List[UInt32]()
			var rkinds = List[UInt32]()
			var rtargets = List[UInt32]()
			var raddends = List[Int]()

			for mi in 0..iface.iface_methods.length() {
				mf := module.funcs[iface.iface_methods[mi].to_int()]
				tsig := declare_thunk_sig(c, module, mf)
				tfn := ms_cl_declare_func(
					c,
					f".thunk.{cty}.{isid}.{mi}",
					tsig,
					CL_LOCAL,
				)
				thunk_ids.append(tfn)
				roffs.append((mi * 8).to_uint32() or 0)
				rkinds.append(CL_RELOC_FUNC)
				rtargets.append(tfn)
				raddends.append(0)
			}

			nm := iface.iface_methods.length()
			drop_name := f"__idrop_{cty}"
			copy_name := f"__icopy_{cty}"
			bcopy_name := f"__ibcopy_{cty}"

			if dt.fn_name_to_idx.contains(drop_name) {
				dfid := declare_import_void1(c, plan_fn_sym(plan, drop_name))
				roffs.append((nm * 8).to_uint32() or 0)
				rkinds.append(CL_RELOC_FUNC)
				rtargets.append(dfid)
				raddends.append(0)
			}

			if dt.fn_name_to_idx.contains(copy_name) {
				cfid := declare_import_i64_1(c, plan_fn_sym(plan, copy_name))
				roffs.append(((nm + 1) * 8).to_uint32() or 0)
				rkinds.append(CL_RELOC_FUNC)
				rtargets.append(cfid)
				raddends.append(0)
			}

			if dt.fn_name_to_idx.contains(bcopy_name) {
				bfid := declare_import_i64_1(c, plan_fn_sym(plan, bcopy_name))
				roffs.append(((nm + 2) * 8).to_uint32() or 0)
				rkinds.append(CL_RELOC_FUNC)
				rtargets.append(bfid)
				raddends.append(0)
			}

			text_name := f"__itext_{cty}"

			if dt.fn_name_to_idx.contains(text_name) {
				tfid := declare_import_void2(c, plan_fn_sym(plan, text_name))
				roffs.append(((nm + 3) * 8).to_uint32() or 0)
				rkinds.append(CL_RELOC_FUNC)
				rtargets.append(tfid)
				raddends.append(0)
			}

			vlen UInt32 := ((nm + 4) * 8).to_uint32() or 32
			vid := ms_cl_declare_data(c, vt_sym, CL_EXPORT, false, false)
			ms_cl_define_data(
				c,
				vid,
				empty_bytes,
				vlen,
				8,
				roffs,
				rkinds,
				rtargets,
				raddends,
			)
			dt.vtable_map[f"{cty}_{isid}"] = vid
			dt.vtables.append(ClIfaceVtable(cty, isid, vid, thunk_ids))
		}
	}

	var seen_sh = Map[String, UInt32]()
	var shape_tys = List[UInt32]()

	for f in module.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		for i in 0..f.ops.length() {
			if f.ops[i] != MOP_CALL { continue }

			callee := module.funcs[f.a[i].to_int()]
			if not callee.is_extern { continue }

			kinds := described_kinds(module, callee.name)
			if not kinds.contains(
				NS_SHAPE
			) { continue }

			addr_idx := shape_addr_in_param(kinds)
			st := if addr_idx >= 0 and addr_idx < callee.param_count.to_int() {
				callee.local_types[addr_idx]
			} else {
				described_type(module, false, MIR_TY_VOID, f.tys[i])
			}
			shape_tys.append(st)
		}
	}

	shape_tys.extend(dt.shape_eq_hash_tys)

	for st in shape_tys {
		sh_sym := cgu_shape_sym(module, plan, st)
		existing_sh := seen_sh.get(sh_sym)

		if existing_sh != null {
			dt.shape_data[st] = existing_sh
			continue
		}

		var sb = ShapeBuild()
		root := shape_of(module, sb, st)
		img_ints := image_bytes(sb, root)
		img_raw := img_ints.map(v => int_to_u8(v))
		img_id := ms_cl_declare_data(c, f".shape.image.{st}", CL_LOCAL, false, false)
		img_len := img_raw.length().to_uint32() or 0
		ms_cl_define_data(
			c,
			img_id,
			Bytes(img_raw),
			img_len,
			8,
			empty_u32,
			empty_u32,
			empty_u32,
			empty_i64,
		)

		var h_roffs = List[UInt32]()
		var h_rkinds = List[UInt32]()
		var h_rtargets = List[UInt32]()
		var h_raddends = List[Int]()

		for at in 0..sb.shapes.length() {
			t := sb.types[at]

			if wants_descriptor(sb, at) and not is_scalar_kind(sb.shapes[at].kind) {
				if t >= MIR_TY_NULLABLE_BASE {
					ensure_extra_desc_common(c, module, plan, dt, defined_tds, t)
					h_roffs.append((at * 40).to_uint32() or 0)
					h_rkinds.append(CL_RELOC_DATA)
					h_rtargets.append(type_desc_data_id(dt, t))
					h_raddends.append(0)
				} else if (
					sb.shapes[at].kind == SK_LIST
					or sb.shapes[at].kind == SK_MAP
					or sb.shapes[at].kind == SK_SET
					or sb.shapes[at].kind == SK_RECORD
					or sb.shapes[at].kind == SK_ALTERNATIVE
				) {
					h_roffs.append((at * 40).to_uint32() or 0)
					h_rkinds.append(CL_RELOC_DATA)
					h_rtargets.append(type_desc_data_id(dt, t))
					h_raddends.append(0)
				}
			}

			th := shape_text_hook(module, t)

			if th != 0 {
				idx := th.to_int() - 1
				tf := module.funcs[idx]
				tsig := declare_internal_sig(c, module, tf)
				tfid := ms_cl_declare_func(c, plan.fn_symbols[idx], tsig, CL_IMPORT)
				h_roffs.append((at * 40 + 8).to_uint32() or 0)
				h_rkinds.append(CL_RELOC_FUNC)
				h_rtargets.append(tfid)
				h_raddends.append(0)
			}

			jh := shape_json_hook(module, t)

			if jh != 0 {
				idx := jh.to_int() - 1
				jf := module.funcs[idx]
				jsig := declare_internal_sig(c, module, jf)
				jfid := ms_cl_declare_func(c, plan.fn_symbols[idx], jsig, CL_IMPORT)
				h_roffs.append((at * 40 + 16).to_uint32() or 0)
				h_rkinds.append(CL_RELOC_FUNC)
				h_rtargets.append(jfid)
				h_raddends.append(0)
			}

			if (sb.shapes[at].flags / 16) % 2 == 1 {
				jsym := cgu_tree_ctor_sym(module, plan, t)
				var cfid = dt.tree_ctor_fns.get(t) or 0

				if not dt.tree_ctor_fns.contains(t) {
					csig := ms_cl_sig_new(c)
					ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
					ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
					ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
					ms_cl_sig_ret(c, csig, CL_I64, CL_EXT_NONE)
					cfid = ms_cl_declare_func(c, jsym, csig, CL_EXPORT)
					dt.tree_ctor_fns[t] = cfid
				}

				h_roffs.append((at * 40 + 32).to_uint32() or 0)
				h_rkinds.append(CL_RELOC_FUNC)
				h_rtargets.append(cfid)
				h_raddends.append(0)
			}
		}

		hooks_len UInt32 := (sb.shapes.length() * 40).to_uint32() or 40
		hooks_id := ms_cl_declare_data(c, f".shape.hooks.{st}", CL_LOCAL, false, false)
		ms_cl_define_data(
			c,
			hooks_id,
			empty_bytes,
			hooks_len,
			8,
			h_roffs,
			h_rkinds,
			h_rtargets,
			h_raddends,
		)

		var d_roffs = List[UInt32]()
		var d_rkinds = List[UInt32]()
		var d_rtargets = List[UInt32]()
		var d_raddends = List[Int]()
		var has_defaults = false

		for mi in 0..sb.members.length() {
			thunk := sb.members[mi].thunk
			if thunk == 0 { continue }

			has_defaults = true

			wfid := shape_default_wrapper(c, dt, sb, mi, thunk)
			d_roffs.append((mi * 8).to_uint32() or 0)
			d_rkinds.append(CL_RELOC_FUNC)
			d_rtargets.append(wfid)
			d_raddends.append(0)
		}

		var t_roffs = List[UInt32]()
		var t_rkinds = List[UInt32]()
		var t_rtargets = List[UInt32]()
		var t_raddends = List[Int]()
		t_roffs.append(0)
		t_rkinds.append(CL_RELOC_DATA)
		t_rtargets.append(img_id)
		t_raddends.append(0)
		t_roffs.append(8)
		t_rkinds.append(CL_RELOC_DATA)
		t_rtargets.append(hooks_id)
		t_raddends.append(0)

		if has_defaults {
			defs_id := ms_cl_declare_data(
				c,
				f".shape.defaults.{st}",
				CL_LOCAL,
				false,
				false,
			)
			ms_cl_define_data(
				c,
				defs_id,
				empty_bytes,
				(sb.members.length() * 8).to_uint32() or 0,
				8,
				d_roffs,
				d_rkinds,
				d_rtargets,
				d_raddends,
			)
			t_roffs.append(16)
			t_rkinds.append(CL_RELOC_DATA)
			t_rtargets.append(defs_id)
			t_raddends.append(0)
		}

		tbl_id := ms_cl_declare_data(c, sh_sym, CL_EXPORT, false, false)
		ms_cl_define_data(
			c,
			tbl_id,
			empty_bytes,
			24,
			8,
			t_roffs,
			t_rkinds,
			t_rtargets,
			t_raddends,
		)
		seen_sh[sh_sym.clone()] = tbl_id
		dt.shape_data[st] = tbl_id
	}

	var seen_jtc = Set[String]()
	for t in dt.tree_ctor_fns.keys() {
		seen_jtc.add(cgu_tree_ctor_sym(module, plan, t))
	}

	for f in module.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		for i in 0..f.ops.length() {
			if f.ops[i] != MOP_CALL { continue }

			callee := module.funcs[f.a[i].to_int()]
			if not callee.is_extern { continue }

			kinds := described_kinds(module, callee.name)
			is_tree := (
				mir_is_result(f.tys[i])
				and native_symbol(callee.name) == "msstd_json_decode"
				and is_json_tree(
					module,
					result_ok_type(module, f.tys[i]),
				)
			)
			if not is_tree and not kinds.contains(
				NS_TREE_CTOR
			) { continue }

			t := result_ok_type(module, f.tys[i])
			jsym := cgu_tree_ctor_sym(module, plan, t)
			if seen_jtc.contains(
				jsym
			) or dt.tree_ctor_fns.contains(t) { continue }

			seen_jtc.add(jsym.clone())

			csig := ms_cl_sig_new(c)
			ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
			ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
			ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
			ms_cl_sig_ret(c, csig, CL_I64, CL_EXT_NONE)
			dt.tree_ctor_fns[t] = ms_cl_declare_func(c, jsym, csig, CL_EXPORT)
		}
	}

	return dt
}

fn import_cgu_desc_ty(
	c UInt64,
	module MirModule,
	plan MirCguPlan,
	var dt ClDataTable,
	var imported Map[String, UInt32],
	var visited Set[UInt32],
	ty UInt32,
) Void {
	if ty < MIR_TY_STRUCT_BASE { return }
	if visited.contains(ty) { return }

	visited.add(ty)

	sym := cgu_type_desc_sym(module, plan, ty)
	var did UInt32 = 0

	if (
		not cgu_is_runtime_desc_sym(sym)
		and sym != "ms_td_i8"
		and sym != "ms_td_i16"
		and sym != "ms_td_i32"
	) {
		existing := imported.get(sym)

		if existing != null {
			did = existing
		} else {
			did = ms_cl_declare_data(c, sym, CL_IMPORT, false, false)
			imported[sym] = did
		}

		if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
			idx := (ty - MIR_TY_STRUCT_BASE).to_int()
			if idx < dt.desc_structs.length() { dt.desc_structs[idx] = did }
		} else if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
			idx := (ty - MIR_TY_ENUM_BASE).to_int()
			if idx < dt.desc_enums.length() { dt.desc_enums[idx] = did }
		} else if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
			idx := (ty - MIR_TY_LIST_BASE).to_int()
			if idx < dt.desc_lists.length() { dt.desc_lists[idx] = did }
		} else if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_PROMISE_BASE {
			idx := map_or_set_idx(ty)
			if idx < dt.desc_maps.length() { dt.desc_maps[idx] = did }
		} else if ty >= MIR_TY_PROMISE_BASE {
			dt.desc_extra[ty] = did
		}
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		import_cgu_desc_ty(
			c,
			module,
			plan,
			dt,
			imported,
			visited,
			ty - MIR_TY_NULLABLE_BASE,
		)
		return
	}

	if mir_is_result(ty) {
		import_cgu_desc_ty(
			c,
			module,
			plan,
			dt,
			imported,
			visited,
			mir_result_ok(module, ty),
		)
		import_cgu_desc_ty(
			c,
			module,
			plan,
			dt,
			imported,
			visited,
			mir_result_err(module, ty),
		)
		return
	}

	if ty >= MIR_TY_FN_BASE { return }

	if ty >= MIR_TY_PROMISE_BASE {
		idx := (ty - MIR_TY_PROMISE_BASE).to_int()
		if idx < module.promise_inners.length() {
			import_cgu_desc_ty(
				c,
				module,
				plan,
				dt,
				imported,
				visited,
				module.promise_inners[idx],
			)
		}
		if module.error_struct_ty != 0 {
			import_cgu_desc_ty(
				c,
				module,
				plan,
				dt,
				imported,
				visited,
				module.error_struct_ty,
			)
		}
		return
	}

	if ty >= MIR_TY_SET_BASE {
		idx := (ty - MIR_TY_SET_BASE).to_int()
		if idx < module.map_keys.length() {
			import_cgu_desc_ty(
				c,
				module,
				plan,
				dt,
				imported,
				visited,
				module.map_keys[idx],
			)
		}
		if idx < module.map_vals.length() {
			import_cgu_desc_ty(
				c,
				module,
				plan,
				dt,
				imported,
				visited,
				module.map_vals[idx],
			)
		}
		return
	}

	if ty >= MIR_TY_MAP_BASE {
		idx := (ty - MIR_TY_MAP_BASE).to_int()
		if idx < module.map_keys.length() {
			import_cgu_desc_ty(
				c,
				module,
				plan,
				dt,
				imported,
				visited,
				module.map_keys[idx],
			)
		}
		if idx < module.map_vals.length() {
			import_cgu_desc_ty(
				c,
				module,
				plan,
				dt,
				imported,
				visited,
				module.map_vals[idx],
			)
		}
		return
	}

	if ty >= MIR_TY_LIST_BASE {
		idx := (ty - MIR_TY_LIST_BASE).to_int()
		if idx < module.list_elems.length() {
			import_cgu_desc_ty(
				c,
				module,
				plan,
				dt,
				imported,
				visited,
				module.list_elems[idx],
			)
		}
	}
}

// Emits static data for a multi-CGU worker object: CGU-local string/list constants plus
// `CL_IMPORT` declarations for only the descriptors, vtables, and shape tables referenced
// by `cgu.func_indices`.
export fn emit_static_data_cgu(
	c UInt64,
	module MirModule,
	plan MirCguPlan,
	cgu MirCgu,
) ClDataTable {
	empty_u32 List[UInt32] := []
	empty_i64 List[Int] := []
	empty_bytes := "".view_bytes()
	var dt = empty_cl_data_table()
	dt.fn_name_to_idx = plan.fn_name_to_idx.clone()
	dt.desc_structs = [0.to_uint32() or 0].repeated(module.structs.length())
	dt.desc_enums = [0.to_uint32() or 0].repeated(module.enums.length())
	dt.desc_lists = [0.to_uint32() or 0].repeated(module.list_elems.length())
	dt.desc_maps = [0.to_uint32() or 0].repeated(module.map_keys.length())

	if module.uses_runtime {
		nl_raw := "\n".view_bytes()
		dt.nl_bytes_id = ms_cl_declare_data(c, ".ms_nl_bytes", CL_LOCAL, false, false)
		ms_cl_define_data(
			c,
			dt.nl_bytes_id,
			nl_raw,
			1,
			1,
			empty_u32,
			empty_u32,
			empty_u32,
			empty_i64,
		)
		dt.nl_str_id = ms_cl_declare_data(c, ".ms_nl", CL_LOCAL, false, false)

		var nl_hdr = List[UInt8]()
		push_zeros(nl_hdr, 8)
		nl_hdr.append(1)
		push_zeros(nl_hdr, 6)
		nl_hdr.append(128)
		ms_cl_define_data(
			c,
			dt.nl_str_id,
			Bytes(nl_hdr),
			16,
			8,
			[0],
			[CL_RELOC_DATA],
			[dt.nl_bytes_id],
			[0],
		)
		dt.desc_int = ms_cl_declare_data(c, "msrt_desc_int", CL_IMPORT, false, false)
		dt.desc_bool = ms_cl_declare_data(c, "msrt_desc_bool", CL_IMPORT, false, false)
		dt.desc_string = ms_cl_declare_data(
			c,
			"msrt_desc_string",
			CL_IMPORT,
			false,
			false,
		)
		dt.desc_bytes = ms_cl_declare_data(
			c,
			"msrt_desc_bytes",
			CL_IMPORT,
			false,
			false,
		)
		dt.desc_float = ms_cl_declare_data(
			c,
			"msrt_desc_float",
			CL_IMPORT,
			false,
			false,
		)
		dt.desc_float32 = ms_cl_declare_data(
			c,
			"msrt_desc_float32",
			CL_IMPORT,
			false,
			false,
		)
		dt.desc_i8 = ms_cl_declare_data(c, "ms_td_i8", CL_IMPORT, false, false)
		dt.desc_i16 = ms_cl_declare_data(c, "ms_td_i16", CL_IMPORT, false, false)
		dt.desc_i32 = ms_cl_declare_data(c, "ms_td_i32", CL_IMPORT, false, false)

		var imported_tds = Map[String, UInt32]()
		var visited = Set[UInt32]()

		for local_i in 0..cgu.func_indices.length() {
			f_idx := cgu.func_indices[local_i]
			f := module.funcs[f_idx]
			import_cgu_desc_ty(c, module, plan, dt, imported_tds, visited, f.ret_type)
			for lt in f.local_types {
				import_cgu_desc_ty(c, module, plan, dt, imported_tds, visited, lt)
			}
			for ty in f.tys {
				import_cgu_desc_ty(c, module, plan, dt, imported_tds, visited, ty)
			}

			for i in 0..f.ops.length() {
				op := f.ops[i]

				if op == MOP_ENV_CLONE or op == MOP_BOX_COPY_DEEP {
					import_cgu_desc_ty(
						c,
						module,
						plan,
						dt,
						imported_tds,
						visited,
						f.b[i],
					)
				} else if op == MOP_CALL {
					callee := module.funcs[f.a[i].to_int()]

					if callee.is_extern {
						import_cgu_desc_ty(
							c,
							module,
							plan,
							dt,
							imported_tds,
							visited,
							callee.ret_type,
						)
						for p in 0..callee.param_count.to_int() {
							import_cgu_desc_ty(
								c,
								module,
								plan,
								dt,
								imported_tds,
								visited,
								callee.local_types[p],
							)
						}
					}
				}
			}

			for s_idx in 0..f.strings.length() {
				s := f.strings[s_idx]
				raw := s.view_bytes()
				n := raw.length().to_uint32() or 0
				did := ms_cl_declare_data(
					c,
					f".str.{local_i}.{s_idx}",
					CL_LOCAL,
					false,
					false,
				)

				if n == 0 {
					ms_cl_define_data(
						c,
						did,
						empty_bytes,
						1,
						1,
						empty_u32,
						empty_u32,
						empty_u32,
						empty_i64,
					)
				} else {
					ms_cl_define_data(
						c,
						did,
						raw,
						n,
						1,
						empty_u32,
						empty_u32,
						empty_u32,
						empty_i64,
					)
				}

				dt.str_data[f"{f_idx}_{s_idx}"] = did
			}

			for k in 0..f.list_consts.length() {
				var raw = List[UInt8]()
				for v in f.list_consts[k] {
					push_i64_le(raw, v)
				}

				size := raw.length().to_uint32() or 0
				did := ms_cl_declare_data(
					c,
					f".lc.{local_i}.{k}",
					CL_LOCAL,
					false,
					false,
				)
				ms_cl_define_data(
					c,
					did,
					Bytes(raw),
					size,
					8,
					empty_u32,
					empty_u32,
					empty_u32,
					empty_i64,
				)
				dt.list_data[f"{f_idx}_{k}"] = did
			}
		}
	}

	var imported_vt = Map[String, UInt32]()
	var imported_sh = Map[String, UInt32]()
	var imported_jtc = Map[String, UInt32]()

	for f_idx in cgu.func_indices {
		f := module.funcs[f_idx]

		for i in 0..f.ops.length() {
			op := f.ops[i]

			if op == MOP_IFACE_BOX {
				cty := f.tys[f.a[i].to_int()]
				isid := f.b[i]
				key := f"{cty}_{isid}"
				if dt.vtable_map.contains(key) { continue }

				vt_sym := cgu_vtable_sym(module, plan, cty, isid)
				existing := imported_vt.get(vt_sym)

				if existing != null {
					dt.vtable_map[key] = existing
				} else {
					vid := ms_cl_declare_data(c, vt_sym, CL_IMPORT, false, false)
					imported_vt[vt_sym] = vid
					dt.vtable_map[key] = vid
				}
			} else if op == MOP_IFACE_IS {
				cty := f.b[i]
				isid := f.tys[f.a[i].to_int()] - MIR_TY_STRUCT_BASE
				key := f"{cty}_{isid}"
				if (
					dt.vtable_map.contains(key)
					or not has_boxed_vtable(module, cty, isid)
				) { continue }

				vt_sym := cgu_vtable_sym(module, plan, cty, isid)
				existing := imported_vt.get(vt_sym)

				if existing != null {
					dt.vtable_map[key] = existing
				} else {
					vid := ms_cl_declare_data(c, vt_sym, CL_IMPORT, false, false)
					imported_vt[vt_sym] = vid
					dt.vtable_map[key] = vid
				}
			} else if op == MOP_CALL {
				callee := module.funcs[f.a[i].to_int()]
				if not callee.is_extern { continue }

				kinds := described_kinds(module, callee.name)
				is_tree := (
					mir_is_result(f.tys[i])
					and native_symbol(
						callee.name
					) == "msstd_json_decode"
					and is_json_tree(
						module,
						result_ok_type(module, f.tys[i]),
					)
				)

				if is_tree or kinds.contains(NS_TREE_CTOR) {
					t := result_ok_type(module, f.tys[i])

					if not dt.tree_ctor_fns.contains(t) {
						jsym := cgu_tree_ctor_sym(module, plan, t)
						existing_j := imported_jtc.get(jsym)

						if existing_j != null {
							dt.tree_ctor_fns[t] = existing_j
						} else {
							csig := ms_cl_sig_new(c)
							ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
							ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
							ms_cl_sig_param(c, csig, CL_I64, CL_EXT_NONE)
							ms_cl_sig_ret(c, csig, CL_I64, CL_EXT_NONE)

							jid := ms_cl_declare_func(c, jsym, csig, CL_IMPORT)
							imported_jtc[jsym] = jid
							dt.tree_ctor_fns[t] = jid
						}
					}
				}

				if not kinds.contains(
					NS_SHAPE
				) { continue }

				addr_idx := shape_addr_in_param(kinds)
				st := if addr_idx >= 0 and addr_idx < callee.param_count.to_int() {
					callee.local_types[addr_idx]
				} else {
					described_type(module, false, MIR_TY_VOID, f.tys[i])
				}
				if dt.shape_data.contains(st) { continue }

				sh_sym := cgu_shape_sym(module, plan, st)
				existing := imported_sh.get(sh_sym)

				if existing != null {
					dt.shape_data[st] = existing
				} else {
					tid := ms_cl_declare_data(c, sh_sym, CL_IMPORT, false, false)
					imported_sh[sh_sym] = tid
					dt.shape_data[st] = tid
				}
			}
		}
	}

	if not dt.tree_ctor_fns.is_empty() {
		tsig := ms_cl_sig_new(c)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I8, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I8, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I8, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_param(c, tsig, CL_I64, CL_EXT_NONE)
		ms_cl_sig_ret(c, tsig, CL_I8, CL_EXT_NONE)
		dt.json_parse_tree_fn = ms_cl_declare_func(
			c,
			"msstd_json_parse_tree",
			tsig,
			CL_IMPORT,
		)
	}

	return dt
}
