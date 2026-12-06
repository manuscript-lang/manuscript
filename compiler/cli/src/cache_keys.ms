// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// Sound content-addressed 32-hex cache keys for ms1 LLVM Release and Cranelift Debug
// objects.
import (
	BytesBuilder from "@std/bytes.ms",

	CACHE_KEY_LEN, binary_id, sha256_hex_prefix from "@cache/binary_id.ms",
	MirBlock, MirEnum, MirFunc, MirModule, MirScope, MirStruct from "@mir/mir.ms",
	Span from "@syntax/span.ms",
)

fn push_bool(var b BytesBuilder, v Bool) Void {
	b.append(if v { 1 } else { 0 })
}

fn push_u32(var b BytesBuilder, v Int) Void {
	b.append_uint32_le(v.to_uint32() or 0)
}

fn push_i64(var b BytesBuilder, v Int) Void {
	b.append_int64_le(v)
}

fn push_str(var b BytesBuilder, s String) Void {
	raw := s.to_bytes()
	push_u32(b, raw.length())
	b.append_bytes(raw)
}

fn push_span(var b BytesBuilder, sp Span) Void {
	b.append_uint32_le(sp.file)
	b.append_uint32_le(sp.start)
	b.append_uint32_le(sp.end)
}

fn push_u32_list(var b BytesBuilder, xs List[UInt32]) Void {
	push_u32(b, xs.length())
	for x in xs { b.append_uint32_le(x) }
}

fn push_bool_list(var b BytesBuilder, xs List[Bool]) Void {
	push_u32(b, xs.length())
	for x in xs { push_bool(b, x) }
}

fn push_str_list(var b BytesBuilder, xs List[String]) Void {
	push_u32(b, xs.length())
	for x in xs { push_str(b, x) }
}

fn lib_identity(path String) String {
	id := binary_id(path)
	if id != null { return id }

	return sha256_hex_prefix(path.to_bytes(), 16)
}

// Computes the 32-hex cache key for one LLVM object compiled from `ir`.
export fn llvm_object_key(
	compiler_id,
	llvm_lib,
	triple,
	pipeline String,
	opt_level Int,
	ir String,
) String {
	var b = BytesBuilder()
	push_str(b, "ms1-llvm-obj-v1")
	push_str(b, compiler_id)
	push_str(b, lib_identity(llvm_lib))
	push_str(b, triple)
	push_str(b, pipeline)
	push_u32(b, opt_level)
	push_str(b, ir)
	return sha256_hex_prefix(b.build(), CACHE_KEY_LEN)
}

fn push_struct(var b BytesBuilder, st MirStruct) Void {
	push_str(b, st.name)
	push_u32_list(b, st.field_types)
	push_str_list(b, st.field_names)
	push_u32_list(b, st.field_default_funcs)
	push_bool(b, st.is_iface)
	push_u32_list(b, st.iface_methods)
	push_bool(b, st.is_word)
	push_bool(b, st.is_foreign)
	push_bool_list(b, st.field_is_ptr)
	push_bool_list(b, st.field_looks)
	push_str(b, st.close_fn)
	push_bool(b, st.close_moves_self)
	push_bool_list(b, st.field_closed)
	b.append_uint32_le(st.text_hook_fn)
	b.append_uint32_le(st.json_hook_fn)
	b.append_uint32_le(st.eq_hook_fn)
	b.append_uint32_le(st.hash_hook_fn)
}

fn push_enum(var b BytesBuilder, en MirEnum) Void {
	push_str(b, en.name)
	push_u32_list(b, en.flat_field_types)
	push_u32_list(b, en.case_flat_offsets)
	push_str_list(b, en.case_names)
	push_str_list(b, en.flat_field_names)
	push_bool(b, en.boxed)
	b.append_uint32_le(en.text_hook_fn)
	b.append_uint32_le(en.json_hook_fn)
	b.append_uint32_le(en.eq_hook_fn)
	b.append_uint32_le(en.hash_hook_fn)
}

fn push_block(var b BytesBuilder, blk MirBlock) Void {
	push_u32_list(b, blk.insts)
	b.append_uint32_le(blk.term)
	push_bool(b, blk.cold)
	push_bool(b, blk.leaves)
}

fn push_scope(var b BytesBuilder, sc MirScope) Void {
	push_str(b, sc.name)
	b.append_uint32_le(sc.file)
	b.append_uint32_le(sc.parent)
	push_span(b, sc.call)
}

fn push_func(var b BytesBuilder, f MirFunc) Void {
	push_str(b, f.name)
	push_bool(b, f.exported)
	push_bool(b, f.is_extern)
	b.append_uint32_le(f.param_count)
	push_u32_list(b, f.local_types)
	b.append_uint32_le(f.ret_type)
	push_u32(b, f.ops.length())
	b.extend(f.ops)
	push_u32_list(b, f.tys)
	push_u32_list(b, f.a)
	push_u32_list(b, f.b)
	push_u32_list(b, f.extra)
	push_u32(b, f.spans.length())
	for sp in f.spans { push_span(b, sp) }
	push_u32(b, f.ints.length())
	for n in f.ints { push_i64(b, n) }
	push_str_list(b, f.strings)
	push_u32(b, f.blocks.length())
	for blk in f.blocks { push_block(b, blk) }
	push_bool(b, f.is_stub)
	push_bool_list(b, f.param_is_var)
	push_u32(b, f.list_consts.length())

	for lc in f.list_consts {
		push_u32(b, lc.length())
		for v in lc { push_i64(b, v) }
	}

	push_i64(b, f.tail_callee)
	push_str(b, f.display)
	push_bool_list(b, f.local_is_ptr)
	push_u32(b, f.scopes.length())
	for sc in f.scopes { push_scope(b, sc) }
	push_u32_list(b, f.inst_scopes)
	push_span(b, f.span)
}

// Computes the 32-hex cache key for one Cranelift Debug object compiled from `mir`.
export fn cranelift_object_key(
	compiler_id,
	cl_lib,
	triple String,
	mir MirModule,
	dwarf_dir String,
	file_paths,
	file_sources List[String],
) String {
	var b = BytesBuilder()
	push_str(b, "ms1-cl-obj-v1")
	push_str(b, compiler_id)
	push_str(b, lib_identity(cl_lib))
	push_str(b, triple)
	push_str(b, dwarf_dir)
	push_str_list(b, file_paths)
	push_str_list(b, file_sources)
	push_bool(b, mir.uses_runtime)
	push_u32(b, mir.structs.length())
	for st in mir.structs { push_struct(b, st) }
	push_u32(b, mir.enums.length())
	for en in mir.enums { push_enum(b, en) }
	push_u32_list(b, mir.list_elems)
	push_u32_list(b, mir.map_keys)
	push_u32_list(b, mir.map_vals)
	push_u32_list(b, mir.promise_inners)
	push_u32_list(b, mir.result_oks)
	push_u32_list(b, mir.result_errs)
	b.append_uint32_le(mir.error_struct_ty)
	b.append_uint32_le(mir.native_failure_ty)

	// Sort map keys so hash is independent of hash-map iteration order.
	var dn_keys = mir.described_natives.keys().map(k => k.clone())
	dn_keys.sort((x, y) => x.compare(y))
	push_u32(b, dn_keys.length())

	for k in dn_keys {
		push_str(b, k)

		vals := mir.described_natives.get(k) or []
		push_u32(b, vals.length())
		for v in vals { push_i64(b, v) }
	}

	var vt_keys = mir.vtable_thunks.keys().map(k => k.clone())
	vt_keys.sort((x, y) => x.compare(y))
	push_u32(b, vt_keys.length())

	for k in vt_keys {
		push_str(b, k)
		b.append_uint32_le(mir.vtable_thunks.get(k) or 0)
	}

	push_str_list(b, mir.source_files)
	push_u32(b, mir.source_line_starts.length())
	for ls in mir.source_line_starts { push_u32_list(b, ls) }
	push_bool_list(b, mir.parks)
	push_u32_list(b, mir.boxed_opts)
	push_bool_list(b, mir.owns_structs)
	push_bool_list(b, mir.owns_enums)
	push_bool_list(b, mir.fn_arg_is_word)
	push_u32(b, mir.fn_param_counts.length())
	for n in mir.fn_param_counts { push_i64(b, n) }
	push_u32(b, mir.funcs.length())
	for f in mir.funcs { push_func(b, f) }
	return sha256_hex_prefix(b.build(), CACHE_KEY_LEN)
}
