// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// Sound content-addressed 32-hex cache keys for ms1 LLVM Release and Cranelift Debug
// objects (both single-unit and multi-CGU).
import (
	BytesBuilder from "@std/bytes.ms",

	CACHE_KEY_LEN, binary_id, sha256_hex_prefix from "@cache/binary_id.ms",
	MirCgu,
	MirCguPlan,
	cgu_fn_symbol_by_name,
	cgu_shape_sym,
	cgu_tree_ctor_sym,
	cgu_type_key,
	cgu_vtable_sym from "@mir/cgu.ms",
	described_kinds,
	described_type,
	has_shape_kind,
	has_tree_ctor_kind,
	native_symbol,
	shape_addr_in_param from "@mir/described.ms",
	display_fn_name,
	display_source_file,
	is_trace_hidden_adapter from "@mir/display.ms",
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
	mir_is_result,
	mir_result_ok from "@mir/mir.ms",
	is_json_tree from "@mir/shape_image.ms",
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

// Computes the 32-hex cache key for the tiny ABI 4 `MsTableSet` aggregator object.
export fn tables_set_key(
	compiler_id,
	backend_lib,
	triple,
	backend_tag String,
	table_syms List[String],
) String {
	var b = BytesBuilder()
	push_str(b, "ms1-tables-set-v1")
	push_str(b, compiler_id)
	push_str(b, lib_identity(backend_lib))
	push_str(b, triple)
	push_str(b, backend_tag)
	push_str_list(b, table_syms)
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

fn push_fn_sig_canon(
	var b BytesBuilder,
	mir MirModule,
	plan MirCguPlan,
	f MirFunc,
) Void {
	push_bool(b, f.is_extern)
	b.append_uint32_le(f.param_count)
	push_bool_list(b, f.param_is_var)
	push_str(b, cgu_type_key(mir, plan, f.ret_type))
	for p in 0..f.param_count.to_int() {
		if p < f.local_types.length() {
			push_str(b, cgu_type_key(mir, plan, f.local_types[p]))
		}
	}
}

// Computes the 32-hex cache key for the multi-CGU Cranelift `__ms_common` object.
// Hashes type tables, canonical signatures, vtables, shapes, and extra descriptor sets
// (without hashing function bodies) so pure body edits cache-hit `__ms_common`.
export fn cranelift_common_key(
	compiler_id,
	cl_lib,
	triple String,
	mir MirModule,
	plan MirCguPlan,
) String {
	var b = BytesBuilder()
	push_str(b, "ms1-cl-common-v1")
	push_str(b, compiler_id)
	push_str(b, lib_identity(cl_lib))
	push_str(b, triple)
	push_bool(b, mir.uses_runtime)
	push_i64(b, plan.main_idx)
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
	push_u32_list(b, mir.boxed_opts)
	push_bool_list(b, mir.owns_structs)
	push_bool_list(b, mir.owns_enums)
	push_bool_list(b, mir.fn_arg_is_word)
	push_u32(b, mir.fn_param_counts.length())
	for n in mir.fn_param_counts { push_i64(b, n) }

	var dn_keys = mir.described_natives.keys().map(k => k.clone())
	dn_keys.sort((x, y) => x.compare(y))
	push_u32(b, dn_keys.length())

	for k in dn_keys {
		push_str(b, k)

		vals := mir.described_natives.get(k) or []
		push_u32(b, vals.length())
		for v in vals { push_i64(b, v) }
	}

	// Hash every function's signature, canonical symbol, and non-body presence.
	push_u32(b, mir.funcs.length())

	for i in 0..mir.funcs.length() {
		f := mir.funcs[i]
		push_str(b, f.name)
		push_str(b, plan.fn_symbols[i])
		push_bool(b, f.blocks.is_empty())
		push_fn_sig_canon(b, mir, plan, f)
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

		for i in 0..f.ops.length() {
			op := f.ops[i]

			if (
				(op == MOP_ENV_CLONE or op == MOP_BOX_COPY_DEEP)
				and f.b[i] >= MIR_TY_PROMISE_BASE
				and not seen_extra.contains(f.b[i])
			) {
				seen_extra.add(f.b[i])
				extra_tys.append(f.b[i])
			} else if (
				op == MOP_IFACE_BOX
				and not f.is_extern
				and not f.blocks.is_empty()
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
					and native_symbol(
						callee.name
					) == "msstd_json_decode"
					and is_json_tree(
						mir,
						mir_result_ok(mir, f.tys[i]),
					)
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

fn push_mapped_span(var b BytesBuilder, sp Span, file_map Map[Int, Int]) Void {
	if sp.file == 0 and sp.start == 0 and sp.end == 0 {
		push_i64(b, -1)
		push_u32(b, 0)
		push_u32(b, 0)
		return
	}

	mapped := file_map.get(sp.file.to_int()) or -1
	push_i64(b, mapped)
	b.append_uint32_le(sp.start)
	b.append_uint32_le(sp.end)
}

// Computes the canonical, order-independent 32-hex cache key for one worker CGU object
// emitted by `emit_cl_cgu`. Contains zero global function/file/type indices so edits or
// reordering in unrelated files produce the exact same key.
export fn cranelift_cgu_key(
	compiler_id,
	cl_lib,
	triple String,
	mir MirModule,
	plan MirCguPlan,
	cgu MirCgu,
	dwarf_dir String,
	file_paths,
	file_sources List[String],
) String {
	var b = BytesBuilder()
	push_str(b, "ms1-cl-cgu-v1")
	push_str(b, compiler_id)
	push_str(b, lib_identity(cl_lib))
	push_str(b, triple)
	push_bool(b, mir.uses_runtime)
	push_str(b, dwarf_dir)
	push_str(b, cgu.name)
	push_str(b, cgu.table_symbol)
	push_str(b, cgu_type_key(mir, plan, mir.error_struct_ty))
	push_str(b, cgu_type_key(mir, plan, mir.native_failure_ty))

	// Local files only (in canonical local order).
	push_u32(b, cgu.local_files.length())

	for gfi in cgu.local_files {
		path := if gfi < file_paths.length() and not file_paths[gfi].is_empty() {
			file_paths[gfi].clone()
		} else if gfi < mir.source_files.length() {
			mir.source_files[gfi].clone()
		} else {
			""
		}
		push_str(b, path)
		push_str(
			b,
			if gfi < mir.source_files.length() {
				display_source_file(mir.source_files[gfi])
			} else {
				""
			}
		)

		if gfi < file_sources.length() and not file_sources[gfi].is_empty() {
			push_bool(b, true)
			push_str(b, file_sources[gfi])
		} else {
			push_bool(b, false)

			if gfi < mir.source_line_starts.length() {
				push_u32_list(b, mir.source_line_starts[gfi])
			} else {
				push_u32(b, 0)
			}
		}
	}

	// Used structs and enums (canonical keys + ownership flags).
	push_u32(b, cgu.used_structs.length())

	for si in cgu.used_structs {
		push_str(b, plan.struct_keys[si])
		push_bool(b, si < mir.owns_structs.length() and mir.owns_structs[si])

		st := mir.structs[si]

		if st.is_iface {
			push_u32(b, st.iface_methods.length())
			for mi in st.iface_methods {
				push_fn_sig_canon(b, mir, plan, mir.funcs[mi.to_int()])
			}
		}
	}

	push_u32(b, cgu.used_enums.length())

	for ei in cgu.used_enums {
		push_str(b, plan.enum_keys[ei])
		push_bool(b, ei < mir.owns_enums.length() and mir.owns_enums[ei])
	}

	// Referenced external & cross-CGU callees (canonical symbols & signatures only).
	push_u32(b, cgu.ref_funcs.length())

	for cid in cgu.ref_funcs {
		cf := mir.funcs[cid]

		if cf.is_extern {
			push_str(b, cf.name)

			kinds := described_kinds(mir, cf.name)
			push_u32(b, kinds.length())
			for k in kinds { push_i64(b, k) }
		} else {
			push_str(b, plan.fn_symbols[cid])
		}

		push_fn_sig_canon(b, mir, plan, cf)
	}

	// Owned functions (canonicalized bodies, zero global IDs).
	push_u32(b, cgu.func_indices.length())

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
		push_bool(b, f_idx < mir.parks.length() and mir.parks[f_idx])
		push_fn_sig_canon(b, mir, plan, f)
		push_bool_list(b, f.local_is_ptr)
		push_u32(b, f.local_types.length())
		for lt in f.local_types { push_str(b, cgu_type_key(mir, plan, lt)) }
		push_u32(b, f.ops.length())
		b.extend(f.ops)
		for ty in f.tys { push_str(b, cgu_type_key(mir, plan, ty)) }

		var skip_extra = Set[Int]()

		for i in 0..f.ops.length() {
			op := f.ops[i]

			if op == MOP_CALL or op == MOP_CLOSURE {
				cid := f.a[i].to_int()

				if cid >= 0 and cid < mir.funcs.length() {
					cf := mir.funcs[cid]
					push_str(
						b,
						if cf.is_extern {
							cf.name.clone()
						} else {
							plan.fn_symbols[cid].clone()
						}
					)
				} else {
					push_str(b, "")
				}

				b.append_uint32_le(f.b[i])

				if (
					op == MOP_CLOSURE
					and f.b[i] != 0
					and f.b[i].to_int() < f.tys.length()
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
				push_str(b, cgu_type_key(mir, plan, MIR_TY_STRUCT_BASE + f.a[i]))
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
				var has_vt = false

				for mf in mir.funcs {
					if mf.is_extern or mf.blocks.is_empty() { continue }

					for mi in 0..mf.ops.length() {
						if (
							mf.ops[mi] == MOP_IFACE_BOX
							and mf.tys[
								mf.a[mi].to_int()
							] == cty
							and mf.b[mi] == isid
						) {
							has_vt = true
							break
						}
					}

					if has_vt { break }
				}

				push_bool(b, has_vt)
				if has_vt {
					push_str(b, cgu_vtable_sym(mir, plan, cty, isid))
				}
			} else if op == MOP_IFACE_TO_STRING {
				b.append_uint32_le(f.a[i])

				isid := f.b[i].to_int()
				push_str(b, cgu_type_key(mir, plan, MIR_TY_STRUCT_BASE + f.b[i]))
				if isid >= 0 and isid < mir.structs.length() {
					push_u32(b, mir.structs[isid].iface_methods.length())
				}
			} else if op == MOP_IFACE_SLOT_DROP {
				b.append_uint32_le(f.a[i])
				push_str(b, cgu_type_key(mir, plan, MIR_TY_STRUCT_BASE + f.b[i]))
			} else if op == MOP_IFACE_CALL {
				b.append_uint32_le(f.a[i])
				b.append_uint32_le(f.b[i])

				ex := f.b[i].to_int()

				if ex + 1 < f.extra.length() {
					skip_extra.add(ex + 1)

					mid := f.extra[ex + 1].to_int()
					if mid >= 0 and mid < mir.funcs.length() {
						push_fn_sig_canon(b, mir, plan, mir.funcs[mid])
					}
				}
			} else if (
				op == MOP_BOX_COPY_DEEP
				or op == MOP_BOX_COPY_SHALLOW
				or op == MOP_ENV_CLONE
			) {
				b.append_uint32_le(f.a[i])
				push_str(b, cgu_type_key(mir, plan, f.b[i]))
			} else {
				b.append_uint32_le(f.a[i])
				b.append_uint32_le(f.b[i])
			}
		}

		push_u32(b, f.extra.length())
		for ei in 0..f.extra.length() {
			b.append_uint32_le(if skip_extra.contains(ei) { 0 } else { f.extra[ei] })
		}
		push_u32(b, f.spans.length())
		for sp in f.spans { push_mapped_span(b, sp, cgu.file_map) }
		push_mapped_span(b, f.span, cgu.file_map)
		push_u32(b, f.ints.length())
		for n in f.ints { push_i64(b, n) }
		push_str_list(b, f.strings)
		push_u32(b, f.blocks.length())
		for blk in f.blocks { push_block(b, blk) }
		push_u32(b, f.list_consts.length())

		for lc in f.list_consts {
			push_u32(b, lc.length())
			for v in lc { push_i64(b, v) }
		}

		push_u32(b, f.scopes.length())

		for sc in f.scopes {
			push_str(b, display_fn_name(sc.name))
			push_bool(b, is_trace_hidden_adapter(sc.name))

			mapped := cgu.file_map.get(sc.file.to_int()) or -1
			push_i64(b, mapped)
			b.append_uint32_le(sc.parent)
			push_mapped_span(b, sc.call, cgu.file_map)
		}

		push_u32_list(b, f.inst_scopes)
	}

	return sha256_hex_prefix(b.build(), CACHE_KEY_LEN)
}
