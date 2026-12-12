// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// Sound content-addressed 32-hex cache keys for ms1 LLVM Release and Cranelift Debug
// objects (both single-unit and multi-CGU).
import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	display_source_file from "@abi/source_path.ms",
	CACHE_KEY_LEN, binary_id, sha256_hex_prefix from "@cache/binary_id.ms",
	is_hex_name from "@cache/cache.ms",
	collect_worker_td_types from "@emit/emit_llvm.ms",
	build_line_table from "@emit_cl/cl_rt.ms",
	MirCgu,
	MirCguPlan,
	cgu_fn_symbol_by_name,
	cgu_shape_sym,
	cgu_tree_ctor_sym,
	cgu_type_desc_sym,
	cgu_type_key,
	cgu_vtable_sym from "@mir/cgu.ms",
	described_kinds,
	described_type,
	has_shape_kind,
	has_tree_ctor_kind,
	native_symbol,
	shape_addr_in_param from "@mir/described.ms",
	display_fn_name, is_trace_hidden_adapter from "@mir/display.ms",
	MIR_TY_PROMISE_BASE,
	MIR_TY_STRUCT_BASE,
	MIR_TY_VOID,
	MOP_BOX_COPY_DEEP,
	MOP_BOX_COPY_SHALLOW,
	MOP_CALL,
	MOP_CLOSURE,
	MOP_CLOSURE_BORROW,
	MOP_ENUM_INIT,
	MOP_ENV_CLONE,
	MOP_IFACE_BOX,
	MOP_IFACE_CALL,
	MOP_IFACE_IS,
	MOP_IFACE_SLOT_DROP,
	MOP_IFACE_TO_STRING,
	MOP_STRUCT_INIT,
	MirBlock,
	MirEnum,
	MirFunc,
	MirModule,
	MirScope,
	MirStruct,
	edge_args_of,
	mir_is_result,
	mir_result_ok from "@mir/mir.ms",
	enum_needs_drop, struct_needs_drop from "@mir/needs_drop.ms",
	is_json_tree from "@mir/shape_image.ms",
	ProjectGraph from "@syntax/graph.ms",
	Span from "@syntax/span.ms",
)

fn push_bool(var b &BytesBuilder, v Bool) Void {
	b.append(if v { 1 } else { 0 })
}

fn push_u32(var b &BytesBuilder, v Int) Void {
	b.append_uint32_le(v.to_uint32() or 0)
}

fn push_i64(var b &BytesBuilder, v Int) Void {
	b.append_int64_le(v)
}

fn push_str(var b &BytesBuilder, s &String) Void {
	raw := s.view_bytes()
	push_u32(b, raw.length().to_int_wrapping())
	b.append_bytes(raw)
}

fn push_u32_list(var b &BytesBuilder, xs &List[UInt32]) Void {
	push_u32(b, xs.length().to_int_wrapping())
	for x in xs { b.append_uint32_le(x) }
}

fn push_bool_list(var b &BytesBuilder, xs &List[Bool]) Void {
	push_u32(b, xs.length().to_int_wrapping())
	for x in xs { push_bool(b, x) }
}

fn push_str_list(var b &BytesBuilder, xs &List[String]) Void {
	push_u32(b, xs.length().to_int_wrapping())
	for x in xs { push_str(b, x) }
}

export fn resolve_lib_identity(path &String) String {
	id := binary_id(path)
	if id != null { return id }

	return sha256_hex_prefix(path.view_bytes(), 16)
}

fn lib_identity(path &String) String => resolve_lib_identity(path)

// Computes the 32-hex cache key for one LLVM object using a pre-resolved `llvm_lib_id`.
export fn llvm_object_key_with_id(
	compiler_id, llvm_lib_id, triple, pipeline &String, opt_level Int, ir &String
) String {
	var b = BytesBuilder()
	push_str(b, "ms1-llvm-obj-v1")
	push_str(b, compiler_id)
	push_str(b, llvm_lib_id)
	push_str(b, triple)
	push_str(b, pipeline)
	push_u32(b, opt_level)
	push_str(b, ir)
	return sha256_hex_prefix(b.build(), CACHE_KEY_LEN)
}

// Computes the 32-hex cache key for one LLVM object compiled from `ir`.
export fn llvm_object_key(
	compiler_id, llvm_lib, triple, pipeline &String, opt_level Int, ir &String
) String => llvm_object_key_with_id(
	compiler_id, lib_identity(llvm_lib), triple, pipeline, opt_level, ir
)

// Computes the 32-hex cache key for the tiny ABI 4 `MsTableSet` aggregator object using
// a pre-resolved `backend_lib_id`.
export fn tables_set_key_with_id(
	compiler_id, backend_lib_id, triple, backend_tag &String, table_syms &List[String]
) String {
	var b = BytesBuilder()
	push_str(b, "ms1-tables-set-v1")
	push_str(b, compiler_id)
	push_str(b, backend_lib_id)
	push_str(b, triple)
	push_str(b, backend_tag)
	push_str_list(b, table_syms)
	return sha256_hex_prefix(b.build(), CACHE_KEY_LEN)
}

// Computes the 32-hex cache key for the tiny ABI 4 `MsTableSet` aggregator object.
export fn tables_set_key(
	compiler_id, backend_lib, triple, backend_tag &String, table_syms &List[String]
) String => tables_set_key_with_id(
	compiler_id, lib_identity(backend_lib), triple, backend_tag, table_syms
)

fn push_struct(var b &BytesBuilder, st &MirStruct) Void {
	push_str(b, st.name)
	push_u32_list(b, st.field_types)
	push_str_list(b, st.field_names)
	push_u32_list(b, st.field_default_funcs)
	push_bool(b, st.is_iface)
	push_u32_list(b, st.iface_methods)
	push_bool(b, st.is_word)
	push_bool(b, st.is_foreign)
	push_bool(b, st.c_struct)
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

fn push_enum(var b &BytesBuilder, en &MirEnum) Void {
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

fn push_block(var b &BytesBuilder, blk &MirBlock) Void {
	push_u32_list(b, blk.insts)
	b.append_uint32_le(blk.term)
	push_bool(b, blk.cold)
	push_bool(b, blk.leaves)
}

fn push_scope(
	var b &BytesBuilder, idx &CguKeyIndex, mir &MirModule, file_map &Map[Int, Int],
	sc &MirScope
) Void {
	push_str(b, sc.name)
	b.append_uint32_le(sc.file)
	b.append_uint32_le(sc.parent)
	push_span_lines(b, idx, mir, sc.call, file_map)
}

fn push_func(
	var b &BytesBuilder, idx &CguKeyIndex, mir &MirModule, file_map &Map[Int, Int],
	f &MirFunc
) Void {
	push_str(b, f.name)
	push_bool(b, f.exported)
	push_bool(b, f.is_extern)
	push_bool(b, f.c_abi)
	b.append_uint32_le(f.param_count)
	push_u32_list(b, f.local_types)
	b.append_uint32_le(f.ret_type)
	push_u32(b, f.ops.length().to_int_wrapping())
	b.extend(f.ops)
	push_u32_list(b, f.tys)
	push_u32_list(b, f.a)
	push_u32_list(b, f.b)
	push_u32_list(b, f.extra)
	push_u32(b, f.spans.length().to_int_wrapping())
	for sp in f.spans { push_span_lines(b, idx, mir, sp, file_map) }
	push_u32(b, f.ints.length().to_int_wrapping())
	for n in f.ints { push_i64(b, n) }
	push_str_list(b, f.strings)
	push_u32(b, f.blocks.length().to_int_wrapping())
	for blk in f.blocks { push_block(b, blk) }
	push_bool(b, f.is_stub)
	push_bool_list(b, f.param_is_var)
	push_bool(b, f.recv_move)
	push_u32(b, f.list_consts.length().to_int_wrapping())

	for lc in f.list_consts {
		push_u32(b, lc.length().to_int_wrapping())
		for v in lc { push_i64(b, v) }
	}

	push_i64(b, f.tail_callee)
	push_str(b, f.display)
	push_bool_list(b, f.local_is_ptr)
	push_u32(b, f.scopes.length().to_int_wrapping())
	for sc in f.scopes { push_scope(b, idx, mir, file_map, sc) }
	push_u32_list(b, f.inst_scopes)
	push_span_lines(b, idx, mir, f.span, file_map)

	var keys = f.edge_args.entries().map(e => e.key)
	keys.sort()
	push_u32(b, keys.length().to_int_wrapping())

	for key in keys {
		push_u32(b, key.to_int())
		push_u32_list(b, edge_args_of(f, key / 2, (key % 2).to_int()))
	}
}

// Computes the 32-hex cache key for one Cranelift Debug object compiled from `mir`.
export fn cranelift_object_key(
	compiler_id, cl_lib, triple &String, mir &MirModule, dwarf_dir &String, file_paths,
	file_sources &List[String]
) String {
	var b = BytesBuilder()
	var idx = CguKeyIndex(cl_lib_id: "")
	var file_map = Map[Int, Int]()

	// The emitter reads a line table per file: the source's own when given, else the
	// module's.
	for fi in 0..mir.source_files.length().to_int_wrapping() {
		file_map[fi] = fi
		if (
			fi < file_sources.length().to_int_wrapping()
			and not file_sources[fi].is_empty()
		) {
			note_emit_starts(idx, fi, file_sources[fi])
		}
	}

	push_str(b, "ms1-cl-obj-v2")
	push_str(b, compiler_id)
	push_str(b, lib_identity(cl_lib))
	push_str(b, triple)
	push_str(b, dwarf_dir)
	push_str_list(b, file_paths)
	push_bool(b, mir.uses_runtime)
	push_i64(b, mir.c_abi)
	push_u32(b, mir.structs.length().to_int_wrapping())
	for st in mir.structs { push_struct(b, st) }
	push_u32(b, mir.enums.length().to_int_wrapping())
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
	push_u32(b, dn_keys.length().to_int_wrapping())

	for k in dn_keys {
		push_str(b, k)

		vals := mir.described_natives.get(k) or []
		push_u32(b, vals.length().to_int_wrapping())
		for v in vals { push_i64(b, v) }
	}

	var vt_keys = mir.vtable_thunks.keys().map(k => k.clone())
	vt_keys.sort((x, y) => x.compare(y))
	push_u32(b, vt_keys.length().to_int_wrapping())

	for k in vt_keys {
		push_str(b, k)
		b.append_uint32_le(mir.vtable_thunks.get(k) or 0)
	}

	push_str_list(b, mir.source_files)
	push_bool_list(b, mir.parks)
	push_u32_list(b, mir.boxed_opts)
	push_bool_list(b, mir.owns_structs)
	push_bool_list(b, mir.owns_enums)
	push_bool_list(b, mir.fn_arg_is_word)
	push_u32(b, mir.fn_param_counts.length().to_int_wrapping())
	for n in mir.fn_param_counts { push_i64(b, n) }
	push_u32(b, mir.funcs.length().to_int_wrapping())
	for f in mir.funcs { push_func(b, idx, mir, file_map, f) }
	return sha256_hex_prefix(b.build(), CACHE_KEY_LEN)
}

// Computes the 32-hex cache key for the multi-CGU Cranelift `__ms_common` object using
// a shared `CguKeyIndex`. Hashes type tables, canonical signatures, vtables, shapes,
// and extra descriptor sets (without hashing function bodies) so pure body edits
// cache-hit `__ms_common`.
export fn cranelift_common_key_indexed(
	var idx &CguKeyIndex, compiler_id, triple &String, mir &MirModule, plan &MirCguPlan
) String {
	var b = BytesBuilder()
	push_str(b, "ms1-cl-common-v1")
	push_str(b, compiler_id)
	push_str(b, idx.cl_lib_id)
	push_str(b, triple)
	push_bool(b, mir.uses_runtime)
	push_i64(b, plan.main_idx)
	push_u32(b, mir.structs.length().to_int_wrapping())
	for st in mir.structs { push_struct(b, st) }
	push_u32(b, mir.enums.length().to_int_wrapping())
	for en in mir.enums { push_enum(b, en) }
	push_u32_list(b, mir.list_elems)
	push_u32_list(b, mir.map_keys)
	push_u32_list(b, mir.map_vals)
	push_u32_list(b, mir.promise_inners)
	push_u32_list(b, mir.result_oks)
	push_u32_list(b, mir.result_errs)
	b.append_uint32_le(mir.error_struct_ty)
	b.append_uint32_le(mir.native_failure_ty)
	push_u32_list(b, mir.boxed_opts)
	push_bool_list(b, mir.owns_structs)
	push_bool_list(b, mir.owns_enums)
	push_bool_list(b, mir.fn_arg_is_word)
	push_u32(b, mir.fn_param_counts.length().to_int_wrapping())
	for n in mir.fn_param_counts { push_i64(b, n) }

	var dn_keys = mir.described_natives.keys().map(k => k.clone())
	dn_keys.sort((x, y) => x.compare(y))
	push_u32(b, dn_keys.length().to_int_wrapping())

	for k in dn_keys {
		push_str(b, k)

		vals := mir.described_natives.get(k) or []
		push_u32(b, vals.length().to_int_wrapping())
		for v in vals { push_i64(b, v) }
	}

	push_vtable_thunks(b, mir, plan)

	// Hash every function's signature, canonical symbol, and non-body presence.
	push_u32(b, mir.funcs.length().to_int_wrapping())

	for i in 0..mir.funcs.length().to_int_wrapping() {
		f := mir.funcs[i]
		push_str(b, f.name)
		push_str(b, plan.fn_symbols[i])
		push_bool(b, f.blocks.is_empty())
		push_fn_sig_indexed(b, idx, mir, plan, f)
	}

	// Hash the exact set of extra descriptors, vtables, and shape tables scanned from
	// function bodies by `emit_static_data_common`.
	var extra_tys = List[UInt32]()
	var seen_extra = Set[UInt32]()
	var vt_entries = List[String]()
	var seen_vt = Set[String]()
	var sh_entries = List[String]()
	var seen_sh = Set[String]()
	var jtc_entries = List[String]()
	var seen_jtc = Set[String]()

	for f in mir.funcs {
		if f.ret_type >= MIR_TY_PROMISE_BASE and not seen_extra.contains(f.ret_type) {
			seen_extra.add(f.ret_type)
			extra_tys.append(f.ret_type)
		}

		for lt in f.local_types {
			if lt >= MIR_TY_PROMISE_BASE and not seen_extra.contains(lt) {
				seen_extra.add(lt)
				extra_tys.append(lt)
			}
		}

		for ty in f.tys {
			if ty >= MIR_TY_PROMISE_BASE and not seen_extra.contains(ty) {
				seen_extra.add(ty)
				extra_tys.append(ty)
			}
		}

		for i in 0..f.ops.length().to_int_wrapping() {
			op := f.ops[i]

			if (
				(op == MOP_ENV_CLONE or op == MOP_BOX_COPY_DEEP)
				and f.b[i] >= MIR_TY_PROMISE_BASE and not seen_extra.contains(f.b[i])
			) {
				seen_extra.add(f.b[i])
				extra_tys.append(f.b[i])
			} else if (
				op == MOP_IFACE_BOX and not f.is_extern and not f.blocks.is_empty()
			) {
				cty := f.tys[f.a[i].to_int()]
				isid := f.b[i]
				vt_sym := cgu_vtable_sym(mir, plan, cty, isid)

				if not seen_vt.contains(vt_sym) {
					seen_vt.add(vt_sym.clone())
					vt_entries.append(f"{vt_sym}:{cty}:{isid}")
				}
			} else if op == MOP_CALL and not f.is_extern and not f.blocks.is_empty() {
				callee := mir.funcs[f.a[i].to_int()]
				if not callee.is_extern { continue }

				kinds := described_kinds(mir, callee.name)
				is_tree := (
					mir_is_result(f.tys[i])
					and native_symbol(callee.name) == "msstd_json_decode"
					and is_json_tree(mir, mir_result_ok(mir, f.tys[i]))
				)

				if is_tree or has_tree_ctor_kind(kinds) {
					t := mir_result_ok(mir, f.tys[i])
					jsym := cgu_tree_ctor_sym(mir, plan, t)

					if not seen_jtc.contains(jsym) {
						seen_jtc.add(jsym.clone())
						jtc_entries.append(f"{jsym}:{t}")
					}
				}

				if not has_shape_kind(kinds) { continue }

				addr_idx := shape_addr_in_param(kinds)
				st := if addr_idx >= 0 and addr_idx < callee.param_count.to_int() {
					callee.local_types[addr_idx]
				} else {
					described_type(mir, false, MIR_TY_VOID, f.tys[i])
				}
				sh_sym := cgu_shape_sym(mir, plan, st)

				if not seen_sh.contains(sh_sym) {
					seen_sh.add(sh_sym.clone())
					sh_entries.append(f"{sh_sym}:{st}")
				}
			}
		}
	}

	push_u32_list(b, extra_tys)
	push_str_list(b, vt_entries)
	push_str_list(b, sh_entries)
	push_str_list(b, jtc_entries)
	return sha256_hex_prefix(b.build(), CACHE_KEY_LEN)
}

export fn cranelift_common_key(
	compiler_id, cl_lib, triple &String, mir &MirModule, plan &MirCguPlan
) String {
	var idx = build_cgu_key_index(mir, plan, lib_identity(cl_lib))
	return cranelift_common_key_indexed(idx, compiler_id, triple, mir, plan)
}

// Precomputed per-MirModule lookup tables shared across all worker CGUs so hashing
// 300+ CGUs avoids re-reading `cl_lib`, re-hashing source texts, re-allocating
// canonical type-key strings, and O(N^2) `MOP_IFACE_IS` scans. `emit_starts` is
// keyed by file index, so a `CguKeyIndex` must not be reused across different
// `file_sources` lists.
export type CguKeyIndex {
	cl_lib_id String
	ty_keys Map[UInt32, Bytes] = Map[UInt32, Bytes]()
	emit_starts Map[Int, List[UInt32]] = Map[Int, List[UInt32]]()
	boxed_ifaces Set[Int] = Set[Int]()
}

fn iface_pair_key(cty, isid UInt32) Int => cty.to_int() * 4294967296 + isid.to_int()

export fn build_cgu_key_index(
	mir &MirModule, plan &MirCguPlan, cl_lib_id &String
) CguKeyIndex {
	var boxed = Set[Int]()

	for mf in mir.funcs {
		if mf.is_extern or mf.blocks.is_empty() { continue }

		for mi in 0..mf.ops.length().to_int_wrapping() {
			if mf.ops[mi] == MOP_IFACE_BOX {
				cty := mf.tys[mf.a[mi].to_int()]
				isid := mf.b[mi]
				boxed.add(iface_pair_key(cty, isid))
			}
		}
	}

	return CguKeyIndex(cl_lib_id: cl_lib_id.clone(), boxed_ifaces: boxed)
}

fn push_ty_key_indexed(
	var b &BytesBuilder, var idx &CguKeyIndex, mir &MirModule, plan &MirCguPlan,
	ty UInt32
) Void {
	cached := idx.ty_keys.get(ty)

	if cached != null {
		b.append_bytes(cached)
		return
	}

	s := cgu_type_key(mir, plan, ty)
	raw := s.view_bytes()
	var entry = BytesBuilder()
	push_u32(entry, raw.length().to_int_wrapping())
	entry.append_bytes(raw)

	built := entry.build()
	b.append_bytes(built)
	idx.ty_keys[ty] = built
}

// Per-CGU local type interning: emits each distinct canonical type key once per CGU,
// and a compact 5-byte local ID on every subsequent occurrence. Injective and
// order-independent across unrelated module reorderings.
fn push_ty_interned(
	var b &BytesBuilder, var idx &CguKeyIndex, var local_tys &Map[UInt32, UInt32],
	mir &MirModule, plan &MirCguPlan, ty UInt32
) Void {
	existing := local_tys.get(ty)

	if existing != null {
		b.append(0)
		b.append_uint32_le(existing)
		return
	}

	next_id := local_tys.length().to_uint32() or 0
	local_tys[ty] = next_id
	b.append(1)
	push_ty_key_indexed(b, idx, mir, plan, ty)
}

fn push_vtable_thunks(var b &BytesBuilder, mir &MirModule, plan &MirCguPlan) Void {
	var vt_keys = mir.vtable_thunks.keys().map(k => k.clone())
	vt_keys.sort((x, y) => x.compare(y))
	push_u32(b, vt_keys.length().to_int_wrapping())

	for k in vt_keys {
		push_str(b, k)

		v := mir.vtable_thunks.get(k) or 0
		b.append_uint32_le(v)

		vi := v.to_int()
		push_str(
			b,
			if vi >= 0 and vi < plan.fn_symbols.length().to_int_wrapping() {
				plan.fn_symbols[vi].clone()
			} else {
				""
			}
		)
	}
}

fn push_fn_sig_indexed(
	var b &BytesBuilder, var idx &CguKeyIndex, mir &MirModule, plan &MirCguPlan,
	f &MirFunc
) Void {
	push_bool(b, f.is_extern)
	push_bool(b, f.c_abi)
	b.append_uint32_le(f.param_count)
	push_bool_list(b, f.param_is_var)
	push_ty_key_indexed(b, idx, mir, plan, f.ret_type)
	for p in 0..f.param_count.to_int() {
		if p < f.local_types.length().to_int_wrapping() {
			push_ty_key_indexed(b, idx, mir, plan, f.local_types[p])
		}
	}
}

fn push_fn_sig_interned(
	var b &BytesBuilder, var idx &CguKeyIndex, var local_tys &Map[UInt32, UInt32],
	mir &MirModule, plan &MirCguPlan, f &MirFunc
) Void {
	push_bool(b, f.is_extern)
	push_bool(b, f.c_abi)
	b.append_uint32_le(f.param_count)
	push_bool_list(b, f.param_is_var)
	push_ty_interned(b, idx, local_tys, mir, plan, f.ret_type)
	for p in 0..f.param_count.to_int() {
		if p < f.local_types.length().to_int_wrapping() {
			push_ty_interned(b, idx, local_tys, mir, plan, f.local_types[p])
		}
	}
}

// The line starts the Cranelift emitter reads for one file: its source's own table when
// the source is given (`emit_cranelift_object_cgu`), else `mir.source_line_starts`.
fn note_emit_starts(var idx &CguKeyIndex, gfi Int, source &String) Void {
	if idx.emit_starts.contains(gfi) { return }

	idx.emit_starts[gfi] = build_line_table(source).starts
}

// The 1-based line of `offset`; 0 when the file has no table (callers then fall back to
// 1).
fn line_in(starts &List[UInt32], offset UInt32) Int {
	if starts.is_empty() { return 0 }

	var lo = 0
	var hi = starts.length().to_int_wrapping() - 1

	while lo < hi {
		mid := (lo + hi + 1) / 2

		if starts[mid] <= offset { lo = mid } else { hi = mid - 1 }
	}

	return lo + 1
}

fn mir_line(mir &MirModule, fi Int, offset UInt32) Int {
	if fi < 0 or fi >= mir.source_line_starts.length().to_int_wrapping() { return 0 }
	return line_in(mir.source_line_starts[fi], offset)
}

// The line the emitter writes for a span: its table's, for a file the CGU owns.
fn emit_table_line(
	idx &CguKeyIndex, mir &MirModule, fi, mapped Int, offset UInt32
) Int {
	table := idx.emit_starts.get(fi)
	if mapped >= 0 and table != null { return line_in(table, offset) }

	return mir_line(mir, fi, offset)
}

// A span reaches object code only as a line: `emit_srcloc_span`, `span_line` and the
// fault tables' `line_of` all turn its start into a line. Hashing the line (not the
// byte offsets or the file text) keeps a comment, a longer line or an edit elsewhere in
// the file from invalidating objects whose code sits on the same lines.
fn push_span_lines(
	var b &BytesBuilder, idx &CguKeyIndex, mir &MirModule, sp &Span,
	file_map &Map[Int, Int]
) Void {
	if sp.file == 0 and sp.start == 0 and sp.end == 0 {
		b.append_uint32_le(4294967295)
		b.append_uint32_le(0)
		b.append_uint32_le(0)
		return
	}

	fi := sp.file.to_int()
	mapped := file_map.get(fi) or -1
	b.append_uint32_le(if mapped < 0 { 4294967295 } else { mapped.to_uint32() or 0 })

	global_line := mir_line(mir, fi, sp.start)
	emit_line := emit_table_line(idx, mir, fi, mapped, sp.start)
	b.append_uint32_le(emit_line.to_uint32() or 0)
	b.append_uint32_le(global_line.to_uint32() or 0)
}

// The debug file a function, scope or span names when the CGU does not own it: LLVM
// writes its name into the module, so the name is part of the key (once per file).
fn push_unmapped_file(
	var b &BytesBuilder, mir &MirModule, var seen &Set[Int], fi Int,
	file_map &Map[Int, Int]
) Void {
	if file_map.contains(fi) or seen.contains(fi) { return }

	seen.add(fi)

	if fi >= 0 and fi < mir.source_files.length().to_int_wrapping() {
		push_str(b, display_source_file(mir.source_files[fi]))
	} else {
		push_str(b, "")
	}
}

fn push_unmapped_span_file(
	var b &BytesBuilder, mir &MirModule, var seen &Set[Int], sp &Span,
	file_map &Map[Int, Int]
) Void {
	if sp.file == 0 and sp.start == 0 and sp.end == 0 { return }

	push_unmapped_file(b, mir, seen, sp.file.to_int(), file_map)
}

fn push_cgu_func_bodies_interned(
	var b &BytesBuilder, var idx &CguKeyIndex, var local_tys &Map[UInt32, UInt32],
	mir &MirModule, plan &MirCguPlan, cgu &MirCgu, hash_unmapped_dbg Bool
) Void {
	// Owned functions (canonicalized bodies, zero global IDs).
	push_u32(b, cgu.func_indices.length().to_int_wrapping())

	var seen_unmapped = Set[Int]()

	for f_idx in cgu.func_indices {
		f := mir.funcs[f_idx]
		push_str(b, plan.fn_symbols[f_idx])

		dname := if f.display.is_empty() {
			display_fn_name(f.name)
		} else {
			f.display.clone()
		}
		push_str(b, dname)
		push_bool(b, is_trace_hidden_adapter(f.name))
		push_bool(b, f.exported)
		push_bool(b, f.is_stub)
		push_bool(b, f.tail_callee >= 0)
		push_bool(b, f_idx < mir.parks.length().to_int_wrapping() and mir.parks[f_idx])
		push_fn_sig_interned(b, idx, local_tys, mir, plan, f)
		push_bool_list(b, f.local_is_ptr)
		push_u32(b, f.local_types.length().to_int_wrapping())
		for lt in f.local_types {
			push_ty_interned(b, idx, local_tys, mir, plan, lt)
		}
		push_u32(b, f.ops.length().to_int_wrapping())
		b.extend(f.ops)
		for ty in f.tys { push_ty_interned(b, idx, local_tys, mir, plan, ty) }

		var skip_extra = Set[Int]()

		for i in 0..f.ops.length().to_int_wrapping() {
			op := f.ops[i]

			if op == MOP_CALL or op == MOP_CLOSURE {
				cid := f.a[i].to_int()

				if cid >= 0 and cid < mir.funcs.length().to_int_wrapping() {
					cf := mir.funcs[cid]
					push_str(
						b,
						if cf.is_extern {
							cf.name.clone()
						} else {
							plan.fn_symbols[cid].clone()
						}
					)

					if op == MOP_CALL {
						push_bool(b, f.tail_callee == cid)

						if (
							cf.is_extern and mir_is_result(f.tys[i])
							and native_symbol(cf.name) == "msstd_json_decode"
							and is_json_tree(mir, mir_result_ok(mir, f.tys[i]))
						) {
							pt_kinds := described_kinds(mir, "msstd_json_parse_tree")
							push_u32(b, pt_kinds.length().to_int_wrapping())
							for pk in pt_kinds { push_i64(b, pk) }
						}
					}
				} else {
					push_str(b, "")
					if op == MOP_CALL { push_bool(b, false) }
				}

				b.append_uint32_le(f.b[i])

				if (
					op == MOP_CLOSURE and f.b[i] != 0
					and f.b[i].to_int() < f.tys.length().to_int_wrapping()
				) {
					ety := f.tys[f.b[i].to_int()]
					push_str(b, cgu_fn_symbol_by_name(plan, f"__env_clone_{ety}") or "")
					push_str(b, cgu_fn_symbol_by_name(plan, f"__env_drop_{ety}") or "")
				}
			} else if op == MOP_CLOSURE_BORROW {
				b.append_uint32_le(f.a[i])
				b.append_uint32_le(f.b[i])
				push_str(b, cgu_fn_symbol_by_name(plan, "__env_free") or "")
			} else if op == MOP_STRUCT_INIT {
				push_ty_interned(
					b, idx, local_tys, mir, plan, MIR_TY_STRUCT_BASE + f.a[i]
				)
				b.append_uint32_le(f.b[i])
			} else if op == MOP_ENUM_INIT {
				push_str(b, plan.enum_keys[f.a[i].to_int()])
				b.append_uint32_le(f.b[i])
			} else if op == MOP_IFACE_BOX {
				b.append_uint32_le(f.a[i])
				push_str(b, cgu_vtable_sym(mir, plan, f.tys[f.a[i].to_int()], f.b[i]))
			} else if op == MOP_IFACE_IS {
				b.append_uint32_le(f.a[i])

				cty := f.b[i]
				isid := f.tys[f.a[i].to_int()] - MIR_TY_STRUCT_BASE
				has_vt := idx.boxed_ifaces.contains(iface_pair_key(cty, isid))
				push_bool(b, has_vt)
				if has_vt {
					push_str(b, cgu_vtable_sym(mir, plan, cty, isid))
				}
			} else if op == MOP_IFACE_TO_STRING {
				b.append_uint32_le(f.a[i])

				isid := f.b[i].to_int()
				push_ty_interned(
					b, idx, local_tys, mir, plan, MIR_TY_STRUCT_BASE + f.b[i]
				)
				if isid >= 0 and isid < mir.structs.length().to_int_wrapping() {
					push_u32(
						b, mir.structs[isid].iface_methods.length().to_int_wrapping()
					)
				}
			} else if op == MOP_IFACE_SLOT_DROP {
				b.append_uint32_le(f.a[i])
				push_ty_interned(
					b, idx, local_tys, mir, plan, MIR_TY_STRUCT_BASE + f.b[i]
				)
			} else if op == MOP_IFACE_CALL {
				b.append_uint32_le(f.a[i])
				b.append_uint32_le(f.b[i])

				ex := f.b[i].to_int()

				if ex + 1 < f.extra.length().to_int_wrapping() {
					skip_extra.add(ex + 1)

					mid := f.extra[ex + 1].to_int()
					if mid >= 0 and mid < mir.funcs.length().to_int_wrapping() {
						push_fn_sig_interned(
							b, idx, local_tys, mir, plan, mir.funcs[mid]
						)
					}
				}
			} else if (
				op == MOP_BOX_COPY_DEEP or op == MOP_BOX_COPY_SHALLOW
				or op == MOP_ENV_CLONE
			) {
				b.append_uint32_le(f.a[i])
				push_ty_interned(b, idx, local_tys, mir, plan, f.b[i])
			} else {
				b.append_uint32_le(f.a[i])
				b.append_uint32_le(f.b[i])
			}
		}

		push_u32(b, f.extra.length().to_int_wrapping())

		if skip_extra.is_empty() {
			for ev in f.extra { b.append_uint32_le(ev) }
		} else {
			for ei in 0..f.extra.length().to_int_wrapping() {
				b.append_uint32_le(
					if skip_extra.contains(ei) {
						0
					} else {
						f.extra[ei]
					}
				)
			}
		}

		push_u32(b, f.spans.length().to_int_wrapping())

		for sp in f.spans {
			push_span_lines(b, idx, mir, sp, cgu.file_map)
			if hash_unmapped_dbg {
				push_unmapped_span_file(b, mir, seen_unmapped, sp, cgu.file_map)
			}
		}

		push_span_lines(b, idx, mir, f.span, cgu.file_map)
		if hash_unmapped_dbg {
			push_unmapped_file(
				b, mir, seen_unmapped, f.span.file.to_int(), cgu.file_map
			)
		}
		push_u32(b, f.ints.length().to_int_wrapping())
		for n in f.ints { push_i64(b, n) }
		push_str_list(b, f.strings)
		push_u32(b, f.blocks.length().to_int_wrapping())
		for blk in f.blocks { push_block(b, blk) }
		push_u32(b, f.list_consts.length().to_int_wrapping())

		for lc in f.list_consts {
			push_u32(b, lc.length().to_int_wrapping())
			for v in lc { push_i64(b, v) }
		}

		push_u32(b, f.scopes.length().to_int_wrapping())

		for sc in f.scopes {
			push_str(b, display_fn_name(sc.name))
			push_bool(b, is_trace_hidden_adapter(sc.name))

			sfi := sc.file.to_int()
			mapped := cgu.file_map.get(sfi) or -1
			push_i64(b, mapped)
			if hash_unmapped_dbg {
				push_unmapped_file(b, mir, seen_unmapped, sfi, cgu.file_map)
			}
			b.append_uint32_le(sc.parent)
			push_span_lines(b, idx, mir, sc.call, cgu.file_map)
			if hash_unmapped_dbg {
				push_unmapped_span_file(b, mir, seen_unmapped, sc.call, cgu.file_map)
			}
		}

		push_u32_list(b, f.inst_scopes)
	}
}

// Computes the canonical, order-independent 32-hex cache key for one worker CGU object
// emitted by `emit_cl_cgu`, using a shared `CguKeyIndex`.
export fn cranelift_cgu_key_indexed(
	var idx &CguKeyIndex, compiler_id, triple &String, mir &MirModule, plan &MirCguPlan,
	cgu &MirCgu, dwarf_dir &String, file_paths, file_sources &List[String]
) String {
	var b = BytesBuilder()
	var local_tys = Map[UInt32, UInt32]()
	push_str(b, "ms1-cl-cgu-v3")
	push_str(b, compiler_id)
	push_str(b, idx.cl_lib_id)
	push_str(b, triple)
	push_bool(b, mir.uses_runtime)
	push_str(b, dwarf_dir)
	push_str(b, cgu.name)
	push_str(b, cgu.table_symbol)
	push_ty_interned(b, idx, local_tys, mir, plan, mir.error_struct_ty)
	push_ty_interned(b, idx, local_tys, mir, plan, mir.native_failure_ty)

	// Local files only (in canonical local order), hashing each file source once via
	// its SHA-256 digest.
	push_u32(b, cgu.local_files.length().to_int_wrapping())

	for gfi in cgu.local_files {
		path := if gfi < file_paths.length().to_int_wrapping() and not file_paths[gfi].is_empty() {
			file_paths[gfi].clone()
		} else if gfi < mir.source_files.length().to_int_wrapping() {
			mir.source_files[gfi].clone()
		} else {
			""
		}
		push_str(b, path)
		push_str(
			b,
			if gfi < mir.source_files.length().to_int_wrapping() {
				display_source_file(mir.source_files[gfi])
			} else {
				""
			}
		)

		// The lines themselves are hashed with each span (`push_span_lines`); here only
		// which table the emitter reads.
		if (
			gfi < file_sources.length().to_int_wrapping()
			and not file_sources[gfi].is_empty()
		) {
			push_bool(b, true)
			note_emit_starts(idx, gfi, file_sources[gfi])
		} else {
			push_bool(b, false)
		}
	}

	// Used structs and enums (canonical keys + ownership flags).
	push_u32(b, cgu.used_structs.length().to_int_wrapping())

	for si in cgu.used_structs {
		push_str(b, plan.struct_keys[si])
		push_bool(
			b, si < mir.owns_structs.length().to_int_wrapping() and mir.owns_structs[si]
		)

		st := mir.structs[si]

		if st.is_iface {
			push_u32(b, st.iface_methods.length().to_int_wrapping())
			for mi in st.iface_methods {
				push_fn_sig_interned(
					b, idx, local_tys, mir, plan, mir.funcs[mi.to_int()]
				)
			}
		}
	}

	push_u32(b, cgu.used_enums.length().to_int_wrapping())

	for ei in cgu.used_enums {
		push_str(b, plan.enum_keys[ei])
		push_bool(
			b, ei < mir.owns_enums.length().to_int_wrapping() and mir.owns_enums[ei]
		)
	}

	// Referenced external & cross-CGU callees (canonical symbols & signatures only).
	push_u32(b, cgu.ref_funcs.length().to_int_wrapping())

	for cid in cgu.ref_funcs {
		cf := mir.funcs[cid]

		if cf.is_extern {
			push_str(b, cf.name)

			kinds := described_kinds(mir, cf.name)
			push_u32(b, kinds.length().to_int_wrapping())
			for k in kinds { push_i64(b, k) }
		} else {
			push_str(b, plan.fn_symbols[cid])
		}

		push_fn_sig_interned(b, idx, local_tys, mir, plan, cf)
	}

	push_cgu_func_bodies_interned(b, idx, local_tys, mir, plan, cgu, false)
	return sha256_hex_prefix(b.build(), CACHE_KEY_LEN)
}

// Computes the canonical, order-independent 32-hex cache key for one worker CGU object
// emitted by `emit_cl_cgu`.
export fn cranelift_cgu_key(
	compiler_id, cl_lib, triple &String, mir &MirModule, plan &MirCguPlan, cgu &MirCgu,
	dwarf_dir &String, file_paths, file_sources &List[String]
) String {
	var idx = build_cgu_key_index(mir, plan, lib_identity(cl_lib))
	return cranelift_cgu_key_indexed(
		idx, compiler_id, triple, mir, plan, cgu, dwarf_dir, file_paths, file_sources
	)
}

// Computes the 32-hex MIR cache key for the multi-CGU LLVM `__ms_common` object using a
// shared `CguKeyIndex`. Calls `collect_worker_td_types` (shared with
// `emit_common_cgu_ir`) so pure function-body edits that do not introduce new
// descriptors, vtables, shapes, or tree constructors cache-hit `__ms_common` without
// emitting any LLVM IR.
export fn llvm_common_key_indexed(
	var idx &CguKeyIndex, compiler_id, llvm_lib_id, triple, pipeline &String,
	opt_level Int, mir &MirModule, plan &MirCguPlan
) String {
	var b = BytesBuilder()
	dbg_on := mir.uses_runtime and not mir.source_files.is_empty()
	push_str(b, "ms1-llvm-common-v1")
	push_str(b, compiler_id)
	push_str(b, llvm_lib_id)
	push_str(b, triple)
	push_str(b, pipeline)
	push_u32(b, opt_level)
	push_bool(b, mir.uses_runtime)
	push_i64(b, mir.c_abi)
	push_bool(b, dbg_on)
	push_i64(b, plan.main_idx)
	push_str(
		b,
		if not plan.cgus.is_empty() {
			plan.cgus[0].table_symbol.clone()
		} else {
			""
		}
	)
	push_str_list(b, plan.struct_ir_names)
	push_str_list(b, plan.enum_ir_names)
	push_u32(b, mir.structs.length().to_int_wrapping())
	for st in mir.structs { push_struct(b, st) }
	push_u32(b, mir.enums.length().to_int_wrapping())
	for en in mir.enums { push_enum(b, en) }
	push_u32_list(b, mir.list_elems)
	push_u32_list(b, mir.map_keys)
	push_u32_list(b, mir.map_vals)
	push_u32_list(b, mir.promise_inners)
	push_u32_list(b, mir.result_oks)
	push_u32_list(b, mir.result_errs)
	b.append_uint32_le(mir.error_struct_ty)
	b.append_uint32_le(mir.native_failure_ty)
	push_u32_list(b, mir.boxed_opts)
	push_bool_list(b, mir.owns_structs)
	push_bool_list(b, mir.owns_enums)
	push_bool_list(b, mir.fn_arg_is_word)
	push_u32(b, mir.fn_param_counts.length().to_int_wrapping())
	for n in mir.fn_param_counts { push_i64(b, n) }

	var dn_keys = mir.described_natives.keys().map(k => k.clone())
	dn_keys.sort((x, y) => x.compare(y))
	push_u32(b, dn_keys.length().to_int_wrapping())

	for k in dn_keys {
		push_str(b, k)

		vals := mir.described_natives.get(k) or []
		push_u32(b, vals.length().to_int_wrapping())
		for v in vals { push_i64(b, v) }
	}

	push_vtable_thunks(b, mir, plan)

	// Hash every function's name, canonical symbol, body presence, and signature.
	push_u32(b, mir.funcs.length().to_int_wrapping())

	for i in 0..mir.funcs.length().to_int_wrapping() {
		f := mir.funcs[i]
		push_str(b, f.name)
		push_str(b, plan.fn_symbols[i])
		push_bool(b, f.blocks.is_empty())
		push_fn_sig_indexed(b, idx, mir, plan, f)
	}

	// Hash the exact set of worker-referenced type descriptors (shared collector with
	// `emit_common_cgu_ir`), plus vtables, shapes, and JSON tree constructors.
	worker_tds := collect_worker_td_types(mir, plan)
	push_u32(b, worker_tds.length().to_int_wrapping())

	for wt in worker_tds {
		push_str(b, cgu_type_desc_sym(mir, plan, wt))
		b.append_uint32_le(wt)
	}

	var vt_entries = List[String]()
	var seen_vt = Set[String]()
	var sh_entries = List[String]()
	var seen_sh = Set[String]()
	var jtc_entries = List[String]()
	var seen_jtc = Set[String]()

	for f in mir.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		for i in 0..f.ops.length().to_int_wrapping() {
			op := f.ops[i]

			if op == MOP_IFACE_BOX {
				cty := f.tys[f.a[i].to_int()]
				isid := f.b[i]
				vt_sym := cgu_vtable_sym(mir, plan, cty, isid)

				if not seen_vt.contains(vt_sym) {
					seen_vt.add(vt_sym.clone())
					vt_entries.append(f"{vt_sym}:{cty}:{isid}")
				}
			} else if op == MOP_CALL {
				callee := mir.funcs[f.a[i].to_int()]
				if not callee.is_extern { continue }

				kinds := described_kinds(mir, callee.name)
				is_tree := (
					mir_is_result(f.tys[i])
					and native_symbol(callee.name) == "msstd_json_decode"
					and is_json_tree(mir, mir_result_ok(mir, f.tys[i]))
				)

				if is_tree or has_tree_ctor_kind(kinds) {
					t := mir_result_ok(mir, f.tys[i])
					jsym := cgu_tree_ctor_sym(mir, plan, t)

					if not seen_jtc.contains(jsym) {
						seen_jtc.add(jsym.clone())
						jtc_entries.append(f"{jsym}:{t}")
					}
				}

				if not has_shape_kind(kinds) { continue }

				addr_idx := shape_addr_in_param(kinds)
				st := if addr_idx >= 0 and addr_idx < callee.param_count.to_int() {
					callee.local_types[addr_idx]
				} else {
					described_type(mir, false, MIR_TY_VOID, f.tys[i])
				}
				sh_sym := cgu_shape_sym(mir, plan, st)

				if not seen_sh.contains(sh_sym) {
					seen_sh.add(sh_sym.clone())
					sh_entries.append(f"{sh_sym}:{st}")
				}
			}
		}
	}

	push_str_list(b, vt_entries)
	push_str_list(b, sh_entries)
	push_str_list(b, jtc_entries)
	return sha256_hex_prefix(b.build(), CACHE_KEY_LEN)
}

export fn llvm_common_key(
	compiler_id, llvm_lib, triple, pipeline &String, opt_level Int, mir &MirModule,
	plan &MirCguPlan
) String {
	llvm_lib_id := lib_identity(llvm_lib)
	var idx = build_cgu_key_index(mir, plan, llvm_lib_id)
	return llvm_common_key_indexed(
		idx, compiler_id, llvm_lib_id, triple, pipeline, opt_level, mir, plan
	)
}

// Computes the canonical, order-independent 32-hex MIR cache key for one worker CGU
// object emitted by `emit_llvm_worker_cgu_ir`, using a shared `CguKeyIndex`. Probing
// `.ms-cache/obj/` with this key before emitting LLVM IR lets Release builds skip both
// IR emission and LLVM compilation for unchanged CGUs.
export fn llvm_cgu_key_indexed(
	var idx &CguKeyIndex, compiler_id, llvm_lib_id, triple, pipeline &String,
	opt_level Int, mir &MirModule, plan &MirCguPlan, cgu &MirCgu
) String {
	var b = BytesBuilder()
	var local_tys = Map[UInt32, UInt32]()
	dbg_on := mir.uses_runtime and not mir.source_files.is_empty()
	push_str(b, "ms1-llvm-cgu-v2")
	push_str(b, compiler_id)
	push_str(b, llvm_lib_id)
	push_str(b, triple)
	push_str(b, pipeline)
	push_u32(b, opt_level)
	push_bool(b, mir.uses_runtime)
	push_i64(b, mir.c_abi)
	push_bool(b, dbg_on)
	push_str(b, cgu.name)
	push_str(b, cgu.table_symbol)
	push_ty_interned(b, idx, local_tys, mir, plan, mir.error_struct_ty)
	push_ty_interned(b, idx, local_tys, mir, plan, mir.native_failure_ty)
	push_str(b, cgu_fn_symbol_by_name(plan, "__fn_slot_drop") or "")

	if dbg_on {
		push_u32(b, cgu.local_files.length().to_int_wrapping())

		for gfi in cgu.local_files {
			if gfi < mir.source_files.length().to_int_wrapping() {
				push_str(b, mir.source_files[gfi])
				push_str(b, display_source_file(mir.source_files[gfi]))
			} else {
				push_str(b, "")
				push_str(b, "")
			}

			push_bool(
				b,
				gfi < mir.source_line_starts.length().to_int_wrapping()
				and not mir.source_line_starts[gfi].is_empty(),
			)
		}
	}

	// Used structs and enums (canonical keys, IR names, ownership & drop flags).
	push_u32(b, cgu.used_structs.length().to_int_wrapping())

	for si in cgu.used_structs {
		push_str(b, plan.struct_keys[si])
		push_str(b, plan.struct_ir_names[si])
		push_bool(
			b, si < mir.owns_structs.length().to_int_wrapping() and mir.owns_structs[si]
		)
		push_bool(b, struct_needs_drop(mir, si))

		st := mir.structs[si]

		if st.is_iface {
			push_str(b, cgu_fn_symbol_by_name(plan, f"__iface_drop_{si}") or "")
			push_str(b, cgu_fn_symbol_by_name(plan, f"__iface_copy_{si}") or "")
			push_u32(b, st.iface_methods.length().to_int_wrapping())
			for mi in st.iface_methods {
				push_fn_sig_interned(
					b, idx, local_tys, mir, plan, mir.funcs[mi.to_int()]
				)
			}
		}
	}

	push_u32(b, cgu.used_enums.length().to_int_wrapping())

	for ei in cgu.used_enums {
		push_str(b, plan.enum_keys[ei])
		push_str(b, plan.enum_ir_names[ei])
		push_bool(
			b, ei < mir.owns_enums.length().to_int_wrapping() and mir.owns_enums[ei]
		)
		push_bool(b, enum_needs_drop(mir, ei))
	}

	// Referenced external & cross-CGU callees (canonical symbols & signatures only).
	push_u32(b, cgu.ref_funcs.length().to_int_wrapping())

	for cid in cgu.ref_funcs {
		cf := mir.funcs[cid]

		if cf.is_extern {
			push_str(b, cf.name)

			kinds := described_kinds(mir, cf.name)
			push_u32(b, kinds.length().to_int_wrapping())
			for k in kinds { push_i64(b, k) }
		} else {
			push_str(b, plan.fn_symbols[cid])
		}

		push_fn_sig_interned(b, idx, local_tys, mir, plan, cf)
	}

	push_cgu_func_bodies_interned(b, idx, local_tys, mir, plan, cgu, dbg_on)
	return sha256_hex_prefix(b.build(), CACHE_KEY_LEN)
}

export fn llvm_cgu_key(
	compiler_id, llvm_lib, triple, pipeline &String, opt_level Int, mir &MirModule,
	plan &MirCguPlan, cgu &MirCgu
) String {
	llvm_lib_id := lib_identity(llvm_lib)
	var idx = build_cgu_key_index(mir, plan, llvm_lib_id)
	return llvm_cgu_key_indexed(
		idx, compiler_id, llvm_lib_id, triple, pipeline, opt_level, mir, plan, cgu
	)
}

// Decoded program link manifest (`.mslink`): whether the program links the runtime
// archives and the ordered 32-hex object keys passed to `lld`.
export type LinkManifest {
	uses_runtime Bool
	obj_keys List[String]
}

fn strip_cr(s &String) String {
	if s.ends_with("\r") { return s.view(0, s.length() - 1).clone() }
	return s.clone()
}

// Encodes a `.mslink` manifest payload: `MSLK1 <0|1> <count>\n` followed by `<count>`
// 32-hex object keys in exact linker order.
export fn encode_link_manifest(uses_runtime Bool, obj_keys &List[String]) Bytes {
	var b = BytesBuilder()
	rt := if uses_runtime { "1" } else { "0" }
	b.append_bytes(f"MSLK1 {rt} {obj_keys.length()}\n".view_bytes())

	for k in obj_keys {
		b.append_bytes(k.view_bytes())
		b.append(10)
	}

	return b.build()
}

// Strictly decodes a `.mslink` manifest payload. Strips at most one trailing `\r` per
// line (Windows line endings) and rejects truncated payloads, `count <= 0`, non-32-hex
// keys, or extra lines so any corruption degrades cleanly to a miss.
export fn decode_link_manifest(data &Bytes) LinkManifest? {
	text := data.decode_utf8()
	if text == null or not text.ends_with("\n") { return null }

	body := text.view(0, text.length() - 1).clone()
	lines := body.split("\n")
	if lines.length() < 2 { return null }

	header := strip_cr(lines[0].clone())
	parts := header.split(" ")
	if parts.length() != 3 or parts[0] != "MSLK1" { return null }
	if parts[1] != "0" and parts[1] != "1" { return null }

	count := parts[2].parse_int()
	if count == null or count <= 0 or count != (lines.length() - 1).to_int_wrapping() {
		return null
	}

	var keys = List[String](reserve: count.to_uint64_wrapping())

	for i in 1..lines.length().to_int_wrapping() {
		k := strip_cr(lines[i].clone())
		if not is_hex_name(k, CACHE_KEY_LEN) { return null }

		keys.append(k)
	}

	return LinkManifest(uses_runtime: parts[1] == "1", obj_keys: keys)
}

// Computes the 32-hex program cache key for a cleanly loaded `ProjectGraph` and build
// mode, hashing every byte that influences checking, lowering, optimization, or `.o`
// emission.
export fn link_manifest_key(
	compiler_id, backend_lib_id, triple, level &String, tests, need_main, drops,
	force_split Bool, graph &ProjectGraph
) String {
	var b = BytesBuilder()
	push_str(b, "ms1-link-manifest-v1")
	push_str(b, compiler_id)
	push_str(b, backend_lib_id)
	push_str(b, triple)
	push_str(b, level)
	push_bool(b, tests)
	push_bool(b, need_main)
	push_bool(b, drops)
	push_bool(b, force_split)
	push_str(b, graph.stdlib_root)

	var ss_keys = graph.stdlib_sources.keys().map(k => k.clone())
	ss_keys.sort((x, y) => x.compare(y))
	push_u32(b, ss_keys.length().to_int_wrapping())

	for k in ss_keys {
		push_str(b, k)
		push_str(b, graph.stdlib_sources.get(k) or "")
	}

	// Hash `graph.modules` in `0..len` index order (preserving `m.id`, entry
	// `modules[0]`, and `dwarf_dir = dirname(modules[0].path)`).
	push_u32(b, graph.modules.length().to_int_wrapping())

	for m in graph.modules {
		b.append_uint32_le(m.id)
		push_str(b, m.path)
		push_bool(b, m.is_stdlib)
		push_str(b, m.source)
		push_u32_list(b, m.deps)

		var sp_keys = m.spec_to_dep.keys().map(k => k.clone())
		sp_keys.sort((x, y) => x.compare(y))
		push_u32(b, sp_keys.length().to_int_wrapping())

		for sk in sp_keys {
			push_str(b, sk)
			b.append_uint32_le(m.spec_to_dep.get(sk) or 0)
		}
	}

	push_u32_list(b, graph.topo_order)
	return sha256_hex_prefix(b.build(), CACHE_KEY_LEN)
}
