// Canonical order-independent symbol naming and per-file CGU partitioning for
// `MirModule`. Shared by LLVM Release (`tools/ms1/emit`), Cranelift Debug
// (`tools/ms1/emit_cl`), and per-CGU cache key hashing
// (`tools/ms1/cli/src/cache_keys.ms`).
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	HashAlgorithm from "@std/crypto/crypto.ms",

	is_number from "./display.ms",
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
	MIR_TY_SET_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MIR_TY_UINT16,
	MIR_TY_UINT32,
	MIR_TY_UINT64,
	MIR_TY_UINT8,
	MIR_TY_VOID,
	MOP_BOX_COPY_DEEP,
	MOP_BOX_COPY_SHALLOW,
	MOP_CALL,
	MOP_CLOSURE,
	MOP_CLOSURE_BORROW,
	MOP_DROP,
	MOP_ENUM_INIT,
	MOP_ENV_CLONE,
	MOP_ENV_PAYLOAD,
	MOP_IFACE_BOX,
	MOP_IFACE_CALL,
	MOP_IFACE_IS,
	MOP_IFACE_SLOT_DROP,
	MOP_IFACE_TO_STRING,
	MOP_LIST_SORT_CMP,
	MOP_STRUCT_INIT,
	MirFunc,
	MirModule,
	is_boxed_opt,
	is_iface_thunk,
	mir_is_bytes,
	mir_is_result,
	mir_result_err,
	mir_result_ok from "./mir.ms",
)

// Minimum MIR instruction count before Release (LLVM) splits into per-file CGUs,
// keeping small numerical programs in one `internal`-linkage unit for full IPSCCP
// optimization.
export LLVM_SPLIT_INST_THRESHOLD Int := 900
export GLUE_SHARDS Int := 8

export type MirCgu {
	name, cgu_id, table_symbol String
	is_common Bool
	func_indices List[Int]
	local_files List[Int]
	file_map Map[Int, Int]
	ref_funcs List[Int]
	used_structs List[Int]
	used_enums List[Int]
}

export type MirCguPlan {
	multi Bool
	cgus List[MirCgu]
	fn_symbols List[String]
	fn_name_to_idx Map[String, Int]
	struct_keys List[String]
	enum_keys List[String]
	struct_ir_names List[String]
	enum_ir_names List[String]
	main_idx Int
}

export fn empty_cgu_plan() MirCguPlan => MirCguPlan(
	multi: false, cgus: [], fn_symbols: [], fn_name_to_idx: Map[String, Int](),
	struct_keys: [], enum_keys: [], struct_ir_names: [], enum_ir_names: [], main_idx: -1
)

fn hex_nibble(n Int) UInt8 {
	if n < 10 { return (48 + n).to_uint8() or 48 }
	return (87 + n).to_uint8() or 97
}

fn sha256_prefix(data &Bytes, hex_len Int) String {
	digest := HashAlgorithm.Sha256.digest(data)
	var out = BytesBuilder()
	var written = 0

	for i in 0..digest.length().to_int_wrapping() {
		if written >= hex_len { break }

		b := digest.get(i.to_uint64_wrapping()).to_int()
		out.append(hex_nibble(b >> 4))
		written += 1
		if written >= hex_len { break }

		out.append(hex_nibble(b & 15))
		written += 1
	}

	return out.build().decode_utf8() or ""
}

fn hash12(text &String) String => sha256_prefix(text.to_bytes(), 12)

fn hash16(text &String) String => sha256_prefix(text.to_bytes(), 16)

// Normalizes a source path for order-independent provenance without collapsing distinct
// user directories (unlike `display_source_file`, which strips user dirs for traces).
export fn canonical_source_path(path &String) String {
	if path.starts_with("@std/core/") {
		return f"@std/{path.slice(10, path.length())}"
	}
	if path.starts_with("@std/") { return path.clone() }

	norm := path.replace("\\", "/")

	for prefix in ["src/stdlib/", "lib/ms/stdlib/"] {
		if norm.starts_with(prefix) {
			rel := norm.slice(prefix.length(), norm.length())
			if rel.starts_with("core/") {
				return f"@std/{rel.slice(5, rel.length())}"
			}

			return f"@std/{rel}"
		}

		needle := f"/{prefix}"
		idx := norm.index_of(needle)

		if idx != null {
			rel := norm.slice(idx + needle.length(), norm.length())
			if rel.starts_with("core/") {
				return f"@std/{rel.slice(5, rel.length())}"
			}

			return f"@std/{rel}"
		}
	}

	return norm
}

// Extracts module index `mi` from a leading `m<mi>__` prefix, or -1 if absent.
fn leading_module_index(name &String) Int {
	if not name.starts_with("m") { return -1 }

	sep := name.index_of("__")
	if sep == null or sep <= 1 { return -1 }

	digits := name.slice(1, sep)
	if not is_number(digits) { return -1 }

	return digits.parse_int() or -1
}

// Strips a leading `m<mi>__` prefix when present.
fn strip_module_prefix(name &String) String {
	mi := leading_module_index(name)
	if mi < 0 { return name.clone() }

	sep := name.index_of("__") or 0
	return name.slice(sep + 2, name.length())
}

// Strips `M<digits>` / `M<digits>_<digits>...` generic instantiation segments so type
// and function provenance stays stable when instantiation order changes.
fn strip_generic_marks(text &String) String {
	parts := text.split("__")
	var kept = List[String]()

	for p in parts {
		if p.starts_with("M") and p.length() > 1 {
			sub := p.slice(1, p.length()).split("_")
			if not sub.is_empty() and sub.all(s => is_number(s)) { continue }
		}

		kept.append(p.clone())
	}

	if kept.is_empty() { return text.clone() }

	return kept.join("__")
}

// Strips compiler counters (`.spec<N>`, `__lam_<N>`, `__bm_<N>`, `__idrop_<N>`,
// `__ms_test_<N>` (the count of functions before it), etc.)
// from a function name while preserving its semantic stem.
fn strip_fn_counters(name &String) String {
	if name.starts_with("__fnref_") {
		return f"__fnref_{strip_fn_counters(name.slice(8, name.length()))}"
	}

	for prefix in [
		"__lam_", "__bm_", "__idrop_", "__icopy_", "__ibcopy_", "__itext_",
		"__iface_drop_", "__iface_copy_", "__env_drop_", "__env_clone_", "__iface_bi_",
		"__ms_test_"
	] {
		if name.starts_with(prefix) { return prefix.clone() }
	}

	var s = strip_module_prefix(name)
	var suffix = ""

	if s.ends_with(".body") {
		s = s.slice(0, s.length() - 5)
		suffix = ".body"
	}

	spec := (s.last_index_of(".spec") or 18446744073709551615).to_int_wrapping()

	if spec >= 0 and is_number(s.slice((spec + 5).to_uint64_wrapping(), s.length())) {
		s = s.slice(0, spec.to_uint64_wrapping())
		suffix = f".spec{suffix}"
	}

	if is_iface_thunk(s) {
		at := s.last_index_of("__iface") or s.length()
		s = f"{s.slice(0, at)}__iface"
	}

	s = strip_generic_marks(s)
	return f"{s}{suffix}"
}

// Sanitizes a stem for LLVM / Cranelift / linker symbol names (alphanumeric and `_`).
fn safe_symbol_stem(raw &String) String {
	bytes := raw.to_bytes()
	var out = BytesBuilder()
	var limit = bytes.length()
	if limit > 40 { limit = 40 }

	for i in 0..limit {
		b := bytes.get(i).to_int()
		ok_lo := b >= 97 and b <= 122
		ok_hi := b >= 65 and b <= 90
		ok_num := b >= 48 and b <= 57

		if ok_lo or ok_hi or ok_num or b == 95 {
			out.append(b.to_uint8() or 95)
		} else {
			out.append(95)
		}
	}

	res := out.build().decode_utf8() or ""
	if res.is_empty() { return "fn" }

	return res
}

fn resolved_type_label(module &MirModule, name &String) String {
	mi := leading_module_index(name)
	stripped := strip_generic_marks(strip_module_prefix(name))
	if mi >= 0 and mi < module.source_files.length().to_int_wrapping() {
		return f"{canonical_source_path(module.source_files[mi])}::{stripped}"
	}

	return stripped
}

fn canon_ty_rec(module &MirModule, ty UInt32, var visit_s, visit_e &Set[Int]) String {
	if ty == MIR_TY_VOID { return "v" }
	if ty == MIR_TY_BOOL { return "b" }
	if ty == MIR_TY_INT { return "i" }
	if ty == MIR_TY_STRING { return "s" }
	if ty == MIR_TY_INT8 { return "i8" }
	if ty == MIR_TY_INT16 { return "i16" }
	if ty == MIR_TY_INT32 { return "i32" }
	if ty == MIR_TY_UINT8 { return "u8" }
	if ty == MIR_TY_UINT16 { return "u16" }
	if ty == MIR_TY_UINT32 { return "u32" }
	if ty == MIR_TY_UINT64 { return "u64" }
	if ty == MIR_TY_FLOAT32 { return "f32" }
	if ty == MIR_TY_FLOAT64 { return "f64" }
	if mir_is_bytes(ty) { return "by" }

	if ty >= MIR_TY_NULLABLE_BASE {
		inner := ty - MIR_TY_NULLABLE_BASE
		bx := if is_boxed_opt(module, ty) { "1" } else { "0" }
		return f"O({bx},{canon_ty_rec(module, inner, visit_s, visit_e)})"
	}

	if mir_is_result(ty) {
		ok_s := canon_ty_rec(module, mir_result_ok(module, ty), visit_s, visit_e)
		err_s := canon_ty_rec(module, mir_result_err(module, ty), visit_s, visit_e)
		return f"R({ok_s},{err_s})"
	}

	if ty >= MIR_TY_FN_BASE {
		idx := (ty - MIR_TY_FN_BASE).to_int()
		pc := if idx < module.fn_param_counts.length().to_int_wrapping() {
			module.fn_param_counts[idx]
		} else {
			0
		}
		aw := if idx < module.fn_arg_is_word.length().to_int_wrapping() and module.fn_arg_is_word[
			idx
		] {
			"1"
		} else {
			"0"
		}
		return f"Fn({pc},{aw})"
	}

	if ty >= MIR_TY_PROMISE_BASE {
		idx := (ty - MIR_TY_PROMISE_BASE).to_int()
		inner := if idx < module.promise_inners.length().to_int_wrapping() {
			module.promise_inners[idx]
		} else {
			MIR_TY_VOID
		}
		return f"P({canon_ty_rec(module, inner, visit_s, visit_e)})"
	}

	if ty >= MIR_TY_SET_BASE {
		idx := (ty - MIR_TY_SET_BASE).to_int()
		k := if idx < module.map_keys.length().to_int_wrapping() {
			module.map_keys[idx]
		} else {
			MIR_TY_INT
		}
		return f"Set({canon_ty_rec(module, k, visit_s, visit_e)})"
	}

	if ty >= MIR_TY_MAP_BASE {
		idx := (ty - MIR_TY_MAP_BASE).to_int()
		k := if idx < module.map_keys.length().to_int_wrapping() {
			module.map_keys[idx]
		} else {
			MIR_TY_INT
		}
		v := if idx < module.map_vals.length().to_int_wrapping() {
			module.map_vals[idx]
		} else {
			MIR_TY_INT
		}
		return f"M({canon_ty_rec(module, k, visit_s, visit_e)},{canon_ty_rec(module, v, visit_s, visit_e)})"
	}

	if ty >= MIR_TY_LIST_BASE {
		idx := (ty - MIR_TY_LIST_BASE).to_int()
		e := if idx < module.list_elems.length().to_int_wrapping() {
			module.list_elems[idx]
		} else {
			MIR_TY_VOID
		}
		return f"L({canon_ty_rec(module, e, visit_s, visit_e)})"
	}

	if ty >= MIR_TY_ENUM_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		if ei < 0 or ei >= module.enums.length().to_int_wrapping() {
			return f"E?({ei})"
		}

		en := module.enums[ei]
		label := resolved_type_label(module, en.name)
		if visit_e.contains(ei) { return f"E@{label}" }

		visit_e.add(ei)

		var parts = [
			label, if en.boxed { "1" } else { "0" }, en.case_names.join(","),
			en.case_flat_offsets.map(o => f"{o}").join(",")
		]
		for ft in en.flat_field_types {
			parts.append(canon_ty_rec(module, ft, visit_s, visit_e))
		}
		parts.append(if en.eq_hook_fn != 0 { "eq1" } else { "eq0" })
		parts.append(if en.hash_hook_fn != 0 { "ha1" } else { "ha0" })
		parts.append(if en.text_hook_fn != 0 { "tx1" } else { "tx0" })
		parts.append(if en.json_hook_fn != 0 { "js1" } else { "js0" })
		visit_e.remove(ei)
		return f"E({parts.join("|")})"
	}

	if ty >= MIR_TY_STRUCT_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		if si < 0 or si >= module.structs.length().to_int_wrapping() {
			return f"S?({si})"
		}

		st := module.structs[si]
		label := resolved_type_label(module, st.name)
		if visit_s.contains(si) { return f"S@{label}" }

		visit_s.add(si)

		var parts = [
			label, if st.is_iface { "1" } else { "0" },
			if st.is_word { "1" } else { "0" }, if st.is_foreign { "1" } else { "0" },
			if st.c_struct { "1" } else { "0" }, strip_fn_counters(st.close_fn),
			if st.close_moves_self { "1" } else { "0" }, st.field_names.join(",")
		]

		for fi in 0..st.field_types.length().to_int_wrapping() {
			p := if fi < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[
				fi
			] {
				"*"
			} else {
				""
			}
			l := if fi < st.field_looks.length().to_int_wrapping() and st.field_looks[
				fi
			] {
				"&"
			} else {
				""
			}
			c := if fi < st.field_closed.length().to_int_wrapping() and st.field_closed[
				fi
			] {
				"~"
			} else {
				""
			}
			parts.append(
				f"{p}{l}{c}{canon_ty_rec(module, st.field_types[fi], visit_s, visit_e)}"
			)
		}

		// An interface is its method signatures: `Sink[Int]` and `Sink[String]` have no
		// fields and share a label, so only their methods tell them apart.
		for mid in st.iface_methods {
			mf := module.funcs[mid.to_int()]
			sep := (mf.name.last_index_of("__") or 18446744073709551615).to_int_wrapping()
			stem := if sep >= 0 {
				mf.name.slice((sep + 2).to_uint64_wrapping(), mf.name.length())
			} else {
				mf.name.clone()
			}
			sig := (1..mf.param_count.to_int()).map(
				pi => canon_ty_rec(
					module, mf.local_types[pi], visit_s, visit_e
				)
			)
			ret := canon_ty_rec(module, mf.ret_type, visit_s, visit_e)
			parts.append(f"m:{stem}({sig.join(",")}){ret}")
		}

		parts.append(if st.eq_hook_fn != 0 { "eq1" } else { "eq0" })
		parts.append(if st.hash_hook_fn != 0 { "ha1" } else { "ha0" })
		parts.append(if st.text_hook_fn != 0 { "tx1" } else { "tx0" })
		parts.append(if st.json_hook_fn != 0 { "js1" } else { "js0" })
		visit_s.remove(si)
		return f"S({parts.join("|")})"
	}

	return f"T({ty})"
}

// Returns the canonical structural key for `ty` using precomputed struct/enum keys.
export fn cgu_type_key(module &MirModule, plan &MirCguPlan, ty UInt32) String {
	if ty == MIR_TY_VOID { return "v" }
	if ty == MIR_TY_BOOL { return "b" }
	if ty == MIR_TY_INT { return "i" }
	if ty == MIR_TY_STRING { return "s" }
	if ty == MIR_TY_INT8 { return "i8" }
	if ty == MIR_TY_INT16 { return "i16" }
	if ty == MIR_TY_INT32 { return "i32" }
	if ty == MIR_TY_UINT8 { return "u8" }
	if ty == MIR_TY_UINT16 { return "u16" }
	if ty == MIR_TY_UINT32 { return "u32" }
	if ty == MIR_TY_UINT64 { return "u64" }
	if ty == MIR_TY_FLOAT32 { return "f32" }
	if ty == MIR_TY_FLOAT64 { return "f64" }
	if mir_is_bytes(ty) { return "by" }

	if ty >= MIR_TY_NULLABLE_BASE {
		inner := ty - MIR_TY_NULLABLE_BASE
		bx := if is_boxed_opt(module, ty) { "1" } else { "0" }
		return f"O({bx},{cgu_type_key(module, plan, inner)})"
	}

	if mir_is_result(ty) {
		ok_s := cgu_type_key(module, plan, mir_result_ok(module, ty))
		err_s := cgu_type_key(module, plan, mir_result_err(module, ty))
		return f"R({ok_s},{err_s})"
	}

	if ty >= MIR_TY_FN_BASE {
		idx := (ty - MIR_TY_FN_BASE).to_int()
		pc := if idx < module.fn_param_counts.length().to_int_wrapping() {
			module.fn_param_counts[idx]
		} else {
			0
		}
		aw := if idx < module.fn_arg_is_word.length().to_int_wrapping() and module.fn_arg_is_word[
			idx
		] {
			"1"
		} else {
			"0"
		}
		return f"Fn({pc},{aw})"
	}

	if ty >= MIR_TY_PROMISE_BASE {
		idx := (ty - MIR_TY_PROMISE_BASE).to_int()
		inner := if idx < module.promise_inners.length().to_int_wrapping() {
			module.promise_inners[idx]
		} else {
			MIR_TY_VOID
		}
		return f"P({cgu_type_key(module, plan, inner)})"
	}

	if ty >= MIR_TY_SET_BASE {
		idx := (ty - MIR_TY_SET_BASE).to_int()
		k := if idx < module.map_keys.length().to_int_wrapping() {
			module.map_keys[idx]
		} else {
			MIR_TY_INT
		}
		return f"Set({cgu_type_key(module, plan, k)})"
	}

	if ty >= MIR_TY_MAP_BASE {
		idx := (ty - MIR_TY_MAP_BASE).to_int()
		k := if idx < module.map_keys.length().to_int_wrapping() {
			module.map_keys[idx]
		} else {
			MIR_TY_INT
		}
		v := if idx < module.map_vals.length().to_int_wrapping() {
			module.map_vals[idx]
		} else {
			MIR_TY_INT
		}
		return f"M({cgu_type_key(module, plan, k)},{cgu_type_key(module, plan, v)})"
	}

	if ty >= MIR_TY_LIST_BASE {
		idx := (ty - MIR_TY_LIST_BASE).to_int()
		e := if idx < module.list_elems.length().to_int_wrapping() {
			module.list_elems[idx]
		} else {
			MIR_TY_VOID
		}
		return f"L({cgu_type_key(module, plan, e)})"
	}

	if ty >= MIR_TY_ENUM_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		if ei >= 0 and ei < plan.enum_keys.length().to_int_wrapping() {
			return plan.enum_keys[ei].clone()
		}
	}

	if ty >= MIR_TY_STRUCT_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		if si >= 0 and si < plan.struct_keys.length().to_int_wrapping() {
			return plan.struct_keys[si].clone()
		}
	}

	return f"T({ty})"
}

// Returns the canonical cross-CGU `MsTypeDesc` symbol (without leading `@`) for `ty`.
export fn cgu_type_desc_sym(module &MirModule, plan &MirCguPlan, ty UInt32) String {
	if ty == MIR_TY_STRING { return "msrt_desc_string" }
	if ty == MIR_TY_BOOL { return "msrt_desc_bool" }
	if mir_is_bytes(ty) { return "msrt_desc_bytes" }
	if ty == MIR_TY_FLOAT64 { return "msrt_desc_float" }
	if ty == MIR_TY_FLOAT32 { return "msrt_desc_float32" }
	if ty == MIR_TY_INT or ty == MIR_TY_UINT64 { return "msrt_desc_int" }
	if ty == MIR_TY_INT8 or ty == MIR_TY_UINT8 { return "ms_td_i8" }
	if ty == MIR_TY_INT16 or ty == MIR_TY_UINT16 { return "ms_td_i16" }
	if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 { return "ms_td_i32" }

	// Set[T] shares its runtime MsTypeDesc (kind 8, 56 bytes) with the underlying Map
	// slot at the same index, while keeping a distinct cgu_type_key for shapes/vtables.
	if ty >= MIR_TY_SET_BASE and ty < MIR_TY_PROMISE_BASE {
		return cgu_type_desc_sym(module, plan, MIR_TY_MAP_BASE + (ty - MIR_TY_SET_BASE))
	}

	return f"ms_td_{hash16(cgu_type_key(module, plan, ty))}"
}

export fn cgu_is_runtime_desc_sym(sym &String) Bool => sym.starts_with("msrt_desc_")

// Names the functions a vtable's thunks call. Two instances of one generic type can
// share their fields and interface and still run different method bodies, so the vtable
// of each is told apart by the symbols of its methods.
fn vtable_target_syms(module &MirModule, plan &MirCguPlan, cty, isid UInt32) String {
	var owner = ""

	if cty >= MIR_TY_STRUCT_BASE and cty < MIR_TY_ENUM_BASE {
		owner = module.structs[(cty - MIR_TY_STRUCT_BASE).to_int()].name.clone()
	} else if cty >= MIR_TY_ENUM_BASE and cty < MIR_TY_LIST_BASE {
		owner = module.enums[(cty - MIR_TY_ENUM_BASE).to_int()].name.clone()
	}

	iface := module.structs[isid.to_int()]
	var syms = List[String]()

	for mi in 0..iface.iface_methods.length().to_int_wrapping() {
		built := module.vtable_thunks.get(f"{cty}.{isid}.{mi}")
		mf := module.funcs[iface.iface_methods[mi].to_int()]
		sep := (mf.name.last_index_of("__") or 18446744073709551615).to_int_wrapping()
		stem := if sep >= 0 {
			mf.name.slice((sep + 2).to_uint64_wrapping(), mf.name.length())
		} else {
			mf.name.clone()
		}
		var target = -1

		if built != null {
			target = built.to_int()
		} else {
			bi := plan.fn_name_to_idx.get(f"__iface_bi_{cty}_{isid}_{mi}")
			ci := plan.fn_name_to_idx.get(f"{owner}__{stem}")
			target = bi or ci or -1
		}

		if target >= 0 and target < plan.fn_symbols.length().to_int_wrapping() {
			syms.append(plan.fn_symbols[target].clone())
		}
	}

	return syms.join(",")
}

export fn cgu_vtable_sym(module &MirModule, plan &MirCguPlan, cty, isid UInt32) String {
	c_key := cgu_type_key(module, plan, cty)
	i_key := cgu_type_key(module, plan, MIR_TY_STRUCT_BASE + isid)
	targets := vtable_target_syms(module, plan, cty, isid)
	return f"ms_vt_{hash16(f"{c_key}::{i_key}::{targets}")}"
}

export fn cgu_shape_sym(module &MirModule, plan &MirCguPlan, st UInt32) String {
	return f"ms_sh_{hash16(cgu_type_key(module, plan, st))}"
}

export fn cgu_tree_ctor_sym(module &MirModule, plan &MirCguPlan, ty UInt32) String {
	return f"ms_jtc_{hash16(cgu_type_key(module, plan, ty))}"
}

export fn cgu_enum_unit_sym(plan &MirCguPlan, ei, ci Int) String {
	key := if ei >= 0 and ei < plan.enum_ir_names.length().to_int_wrapping() {
		plan.enum_ir_names[ei].clone()
	} else {
		f"e{ei}"
	}
	return f".enum_unit.{key}.{ci}"
}

export fn cgu_sort_cmp_sym(module &MirModule, plan &MirCguPlan, et UInt32) String {
	return f".sortcmp.{hash16(cgu_type_key(module, plan, et))}"
}

export fn cgu_drop_struct_sym(plan &MirCguPlan, si Int) String {
	return f"ms_drop_{plan.struct_ir_names[si]}"
}

export fn cgu_drop_enum_sym(plan &MirCguPlan, ei Int) String {
	return f"ms_drop_{plan.enum_ir_names[ei]}"
}

export fn cgu_fn_symbol_by_name(plan &MirCguPlan, name &String) String? {
	idx := plan.fn_name_to_idx.get(name)
	if idx == null { return null }

	return plan.fn_symbols[idx].clone()
}

fn is_glue_func_name(name &String) Bool {
	if name == "__env_free" or name == "__fn_slot_drop" or is_iface_thunk(name) {
		return true
	}

	for prefix in [
		"__idrop_", "__icopy_", "__ibcopy_", "__itext_", "__iface_drop_",
		"__iface_copy_", "__env_drop_", "__env_clone_", "__iface_bi_"
	] {
		if name.starts_with(prefix) { return true }
	}
	return false
}

// Infers owner source file index for every defined function (-1 = glue shard).
fn compute_owner_files(module &MirModule) List[Int] {
	n := module.funcs.length()
	var owners = (0..n).map(_i => -1)

	for i in 0..n {
		f := module.funcs[i]
		if f.is_extern or f.blocks.is_empty() { continue }
		if is_glue_func_name(f.name) { continue }

		mi := leading_module_index(f.name)

		if mi >= 0 and mi < module.source_files.length().to_int_wrapping() {
			owners[i] = mi
			continue
		}

		// User function or entry `main`: use `f.span.file` when valid.
		fi := f.span.file.to_int()
		has_span := not (f.span.file == 0 and f.span.start == 0 and f.span.end == 0)
		if (
			(has_span or f.name == "main") and fi >= 0
			and fi < module.source_files.length().to_int_wrapping()
			and not f.name.starts_with("__lam_") and not f.name.starts_with("__fnref_")
			and not f.name.starts_with("__bm_")
		) {
			owners[i] = fi
		}
	}

	// Propagate owner file from enclosing creators to lambdas, fnrefs, and bound-method
	// adapters so closures stay in the same CGU as their defining file.
	var changed = true

	while changed {
		changed = false

		for i in 0..n {
			if owners[i] < 0 { continue }

			f := module.funcs[i]

			for blk in f.blocks {
				for id in blk.insts {
					idx := id.to_int()
					if f.ops[idx] != MOP_CLOSURE { continue }

					lam := f.a[idx].to_int()

					if (
						lam >= 0 and lam < n.to_int_wrapping() and owners[lam] < 0
						and not is_glue_func_name(module.funcs[lam].name)
					) {
						owners[lam.to_uint64_wrapping()] = owners[i]
						changed = true
					}
				}
			}
		}
	}

	// Remaining lambdas/adapters with a valid span fall back to their span file.
	for i in 0..n {
		if owners[i] >= 0 { continue }

		f := module.funcs[i]
		if f.is_extern or f.blocks.is_empty() or is_glue_func_name(f.name) { continue }

		fi := f.span.file.to_int()
		has_span := not (f.span.file == 0 and f.span.start == 0 and f.span.end == 0)
		if has_span and fi >= 0 and fi < module.source_files.length().to_int_wrapping() {
			owners[i] = fi
		}
	}

	return owners
}

// Hashes a function's normalized body (opcodes, canonical types, constants, strings,
// callee Pass-1 symbols) to disambiguate Pass-1 symbol collisions without global IDs.
fn normalized_body_hash(
	module &MirModule, plan_stub &MirCguPlan, pass1 &List[String], f &MirFunc
) String {
	var b = BytesBuilder()
	b.append_uint32_le(f.local_types.length().to_uint32() or 0)

	for lt in f.local_types {
		s := cgu_type_key(module, plan_stub, lt).to_bytes()
		b.append_uint32_le(s.length().to_uint32() or 0)
		b.append_bytes(s)
	}

	b.append_uint32_le(f.blocks.length().to_uint32() or 0)

	for blk in f.blocks {
		b.append_uint32_le(blk.insts.length().to_uint32() or 0)

		for id in blk.insts {
			i := id.to_int()
			op := f.ops[i]
			b.append(op)

			tk := cgu_type_key(module, plan_stub, f.tys[i]).to_bytes()
			b.append_uint32_le(tk.length().to_uint32() or 0)
			b.append_bytes(tk)

			if op == MOP_CALL or op == MOP_CLOSURE {
				cid := f.a[i].to_int()
				cname := if cid >= 0 and cid < module.funcs.length().to_int_wrapping() {
					if module.funcs[cid].is_extern {
						module.funcs[cid].name.clone()
					} else {
						pass1[cid].clone()
					}
				} else {
					""
				}
				cb := cname.to_bytes()
				b.append_uint32_le(cb.length().to_uint32() or 0)
				b.append_bytes(cb)
			} else if op == MOP_STRUCT_INIT {
				sk := cgu_type_key(module, plan_stub, MIR_TY_STRUCT_BASE + f.a[i]).to_bytes()
				b.append_uint32_le(sk.length().to_uint32() or 0)
				b.append_bytes(sk)
			} else if op == MOP_ENUM_INIT {
				ek := cgu_type_key(module, plan_stub, MIR_TY_ENUM_BASE + f.a[i]).to_bytes()
				b.append_uint32_le(ek.length().to_uint32() or 0)
				b.append_bytes(ek)
			} else if (
				op == MOP_ENV_CLONE or op == MOP_BOX_COPY_DEEP
				or op == MOP_BOX_COPY_SHALLOW
			) {
				bk := cgu_type_key(module, plan_stub, f.b[i]).to_bytes()
				b.append_uint32_le(bk.length().to_uint32() or 0)
				b.append_bytes(bk)
			}
		}

		ti := blk.term.to_int()
		if ti > 0 and ti < f.ops.length().to_int_wrapping() { b.append(f.ops[ti]) }
	}

	b.append_uint32_le(f.ints.length().to_uint32() or 0)
	for n in f.ints { b.append_int64_le(n) }
	b.append_uint32_le(f.strings.length().to_uint32() or 0)

	for s in f.strings {
		sb := s.to_bytes()
		b.append_uint32_le(sb.length().to_uint32() or 0)
		b.append_bytes(sb)
	}

	b.append_uint32_le(f.list_consts.length().to_uint32() or 0)

	for lc in f.list_consts {
		b.append_uint32_le(lc.length().to_uint32() or 0)
		for v in lc { b.append_int64_le(v) }
	}

	return sha256_prefix(b.build(), 16)
}

fn collect_type_deps(module &MirModule, ty UInt32, var structs, enums &Set[Int]) Void {
	if ty >= MIR_TY_NULLABLE_BASE {
		collect_type_deps(module, ty - MIR_TY_NULLABLE_BASE, structs, enums)
		return
	}

	if mir_is_result(ty) {
		collect_type_deps(module, mir_result_ok(module, ty), structs, enums)
		collect_type_deps(module, mir_result_err(module, ty), structs, enums)
		return
	}

	if ty >= MIR_TY_FN_BASE { return }

	if ty >= MIR_TY_PROMISE_BASE {
		idx := (ty - MIR_TY_PROMISE_BASE).to_int()
		if idx < module.promise_inners.length().to_int_wrapping() {
			collect_type_deps(module, module.promise_inners[idx], structs, enums)
		}
		if module.error_struct_ty != 0 {
			collect_type_deps(module, module.error_struct_ty, structs, enums)
		}
		return
	}

	if ty >= MIR_TY_SET_BASE {
		idx := (ty - MIR_TY_SET_BASE).to_int()
		if idx < module.map_keys.length().to_int_wrapping() {
			collect_type_deps(module, module.map_keys[idx], structs, enums)
		}
		if idx < module.map_vals.length().to_int_wrapping() {
			collect_type_deps(module, module.map_vals[idx], structs, enums)
		}
		return
	}

	if ty >= MIR_TY_MAP_BASE {
		idx := (ty - MIR_TY_MAP_BASE).to_int()
		if idx < module.map_keys.length().to_int_wrapping() {
			collect_type_deps(module, module.map_keys[idx], structs, enums)
		}
		if idx < module.map_vals.length().to_int_wrapping() {
			collect_type_deps(module, module.map_vals[idx], structs, enums)
		}
		return
	}

	if ty >= MIR_TY_LIST_BASE {
		idx := (ty - MIR_TY_LIST_BASE).to_int()
		if idx < module.list_elems.length().to_int_wrapping() {
			collect_type_deps(module, module.list_elems[idx], structs, enums)
		}
		return
	}

	if ty >= MIR_TY_ENUM_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		if ei < 0 or ei >= module.enums.length().to_int_wrapping() or enums.contains(
			ei
		) {
			return
		}

		enums.add(ei)
		for ft in module.enums[ei].flat_field_types {
			collect_type_deps(module, ft, structs, enums)
		}
		return
	}

	if ty >= MIR_TY_STRUCT_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		if (
			si < 0 or si >= module.structs.length().to_int_wrapping()
			or structs.contains(si)
		) {
			return
		}

		structs.add(si)
		for ft in module.structs[si].field_types {
			collect_type_deps(module, ft, structs, enums)
		}
	}
}

fn collect_func_types(
	module &MirModule, f &MirFunc, var structs, enums &Set[Int]
) Void {
	collect_type_deps(module, f.ret_type, structs, enums)
	for lt in f.local_types { collect_type_deps(module, lt, structs, enums) }
	for ty in f.tys { collect_type_deps(module, ty, structs, enums) }

	for i in 0..f.ops.length().to_int_wrapping() {
		op := f.ops[i]

		if op == MOP_STRUCT_INIT {
			collect_type_deps(module, MIR_TY_STRUCT_BASE + f.a[i], structs, enums)
		} else if op == MOP_ENUM_INIT {
			collect_type_deps(module, MIR_TY_ENUM_BASE + f.a[i], structs, enums)
		} else if (
			op == MOP_IFACE_BOX or op == MOP_IFACE_SLOT_DROP
			or op == MOP_IFACE_TO_STRING
		) {
			collect_type_deps(module, MIR_TY_STRUCT_BASE + f.b[i], structs, enums)
		} else if op == MOP_IFACE_IS {
			collect_type_deps(module, f.b[i], structs, enums)
		} else if (
			op == MOP_BOX_COPY_DEEP or op == MOP_BOX_COPY_SHALLOW or op == MOP_ENV_CLONE
		) {
			collect_type_deps(module, f.b[i], structs, enums)
		} else if op == MOP_ENV_PAYLOAD {
			collect_type_deps(module, f.tys[i], structs, enums)
		}
	}
}

fn add_named_ref(
	name_to_idx &Map[String, Int], owned &Set[Int], var refs &Set[Int], name &String
) Void {
	idx := name_to_idx.get(name)
	if idx != null and not owned.contains(idx) {
		refs.add(idx)
	}
}

fn collect_direct_drop_refs(
	module &MirModule, ty UInt32, name_to_idx &Map[String, Int], owned &Set[Int],
	var refs &Set[Int]
) Void {
	if ty >= MIR_TY_NULLABLE_BASE {
		collect_direct_drop_refs(
			module, ty - MIR_TY_NULLABLE_BASE, name_to_idx, owned, refs
		)
		return
	}

	if mir_is_result(ty) {
		collect_direct_drop_refs(
			module, mir_result_ok(module, ty), name_to_idx, owned, refs
		)
		collect_direct_drop_refs(
			module, mir_result_err(module, ty), name_to_idx, owned, refs
		)
		return
	}

	if ty >= MIR_TY_FN_BASE and ty < MIR_TY_NULLABLE_BASE {
		add_named_ref(name_to_idx, owned, refs, "__fn_slot_drop")
		return
	}

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		if (
			si >= 0 and si < module.structs.length().to_int_wrapping()
			and module.structs[si].is_iface
		) {
			add_named_ref(name_to_idx, owned, refs, f"__iface_drop_{si}")
		}
	}
}

fn build_single_cgu(
	module &MirModule, name &String, is_common Bool, func_indices &List[Int],
	fn_symbols &List[String], name_to_idx &Map[String, Int], struct_ir_names,
	enum_ir_names &List[String]
) MirCgu {
	var sorted_funcs = func_indices.clone()

	sorted_funcs.sort(
		(a, b) => {
			cmp := fn_symbols[a].compare(fn_symbols[b])
			if cmp != 0 { return cmp } return a - b
		}
	)

	var owned = Set[Int]()
	for fi in sorted_funcs { owned.add(fi) }

	var refs = Set[Int]()
	var used_s = Set[Int]()
	var used_e = Set[Int]()
	var file_set = Set[Int]()

	for fi in sorted_funcs {
		f := module.funcs[fi]
		collect_func_types(module, f, used_s, used_e)
		if (
			not (f.span.file == 0 and f.span.start == 0 and f.span.end == 0)
			and f.span.file.to_int() < module.source_files.length().to_int_wrapping()
		) {
			file_set.add(f.span.file.to_int())
		}
		for sp in f.spans {
			if (
				not (sp.file == 0 and sp.start == 0 and sp.end == 0)
				and sp.file.to_int() < module.source_files.length().to_int_wrapping()
			) {
				file_set.add(sp.file.to_int())
			}
		}

		for sc in f.scopes {
			if sc.file.to_int() < module.source_files.length().to_int_wrapping() {
				file_set.add(sc.file.to_int())
			}
			if (
				not (
					sc.call.file == 0 and sc.call.start == 0 and sc.call.end == 0
				)
				and sc.call.file.to_int() < module.source_files.length().to_int_wrapping()
			) {
				file_set.add(sc.call.file.to_int())
			}
		}

		for i in 0..f.ops.length().to_int_wrapping() {
			op := f.ops[i]

			if op == MOP_CALL {
				cid := f.a[i].to_int()
				if (
					cid >= 0 and cid < module.funcs.length().to_int_wrapping()
					and not owned.contains(cid)
				) {
					refs.add(cid)
				}
			} else if op == MOP_CLOSURE {
				cid := f.a[i].to_int()
				if (
					cid >= 0 and cid < module.funcs.length().to_int_wrapping()
					and not owned.contains(cid)
				) {
					refs.add(cid)
				}

				env_v := f.b[i]

				if env_v != 0 and env_v.to_int() < f.tys.length().to_int_wrapping() {
					env_tid := f.tys[env_v.to_int()]
					add_named_ref(name_to_idx, owned, refs, f"__env_clone_{env_tid}")
					add_named_ref(name_to_idx, owned, refs, f"__env_drop_{env_tid}")
				}
			} else if op == MOP_CLOSURE_BORROW {
				add_named_ref(name_to_idx, owned, refs, "__env_free")
			} else if op == MOP_IFACE_CALL {
				ex := f.b[i].to_int()

				if ex + 1 < f.extra.length().to_int_wrapping() {
					mid := f.extra[ex + 1].to_int()
					if mid >= 0 and mid < module.funcs.length().to_int_wrapping() {
						collect_func_types(module, module.funcs[mid], used_s, used_e)
					}
				}
			} else if op == MOP_DROP {
				collect_direct_drop_refs(module, f.tys[i], name_to_idx, owned, refs)
			} else if op == MOP_LIST_SORT_CMP {
				cv := f.b[i].to_int()

				if cv < f.ops.length().to_int_wrapping() and f.ops[cv] == MOP_CLOSURE {
					cid := f.a[cv].to_int()
					if (
						cid >= 0 and cid < module.funcs.length().to_int_wrapping()
						and not owned.contains(cid)
					) {
						refs.add(cid)
					}
				}
			}
		}
	}

	var ref_list = refs.values()

	for cid in ref_list {
		cf := module.funcs[cid]
		collect_type_deps(module, cf.ret_type, used_s, used_e)
		for p in 0..cf.param_count.to_int() {
			if p < cf.local_types.length().to_int_wrapping() {
				collect_type_deps(module, cf.local_types[p], used_s, used_e)
			}
		}
	}

	ref_list.sort(
		(a, b) => {
			sa := if module.funcs[a].is_extern {
				module.funcs[a].name.clone()
			} else {
				fn_symbols[a].clone()
			} sb := if module.funcs[b].is_extern {
				module.funcs[b].name.clone()
			} else {
				fn_symbols[b].clone()
			} cmp := sa.compare(sb)
			if cmp != 0 { return cmp } return a - b
		}
	)

	var local_files = file_set.values()

	local_files.sort(
		(a, b) => {
			cmp := canonical_source_path(module.source_files[a]).compare(
				canonical_source_path(module.source_files[b])
			)
			if cmp != 0 { return cmp } return a - b
		}
	)

	var file_map = Map[Int, Int]()
	for li in 0..local_files.length().to_int_wrapping() {
		file_map[local_files[li]] = li
	}

	var used_structs = used_s.values()

	used_structs.sort(
		(a, b) => {
			cmp := struct_ir_names[a].compare(struct_ir_names[b])
			if cmp != 0 { return cmp } return a - b
		}
	)

	var used_enums = used_e.values()

	used_enums.sort(
		(a, b) => {
			cmp := enum_ir_names[a].compare(enum_ir_names[b])
			if cmp != 0 { return cmp } return a - b
		}
	)

	cid := hash16(name)
	return MirCgu(
		name: name.clone(), cgu_id: cid.clone(), table_symbol: f"ms_tables_{cid}",
		is_common: is_common, func_indices: sorted_funcs, local_files: local_files,
		file_map: file_map, ref_funcs: ref_list, used_structs: used_structs,
		used_enums: used_enums
	)
}

// Decides whether `module` should be split into per-file CGUs for the requested build
// mode.
export fn should_split_module(module &MirModule, is_release, force_split Bool) Bool {
	var defined_files = Set[String]()
	var defined_funcs = 0
	var total_insts = 0

	for f in module.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		defined_funcs += 1
		total_insts += f.ops.length().to_int_wrapping()

		mi := leading_module_index(f.name)

		if mi >= 0 and mi < module.source_files.length().to_int_wrapping() {
			defined_files.add(canonical_source_path(module.source_files[mi]))
		} else if f.span.file.to_int() < module.source_files.length().to_int_wrapping() {
			defined_files.add(
				canonical_source_path(
					module.source_files[f.span.file.to_int()]
				)
			)
		}
	}

	if defined_files.length() < 2 { return false }
	if force_split { return true }
	if is_release { return total_insts >= LLVM_SPLIT_INST_THRESHOLD }

	return defined_funcs >= 4
}

// Builds canonical order-independent symbol tables and partitions `module` into CGUs.
export fn build_cgu_plan(module &MirModule, multi Bool) MirCguPlan {
	var struct_keys = List[String]()
	var struct_ir_names = List[String]()

	for si in 0..module.structs.length().to_int_wrapping() {
		var vs = Set[Int]()
		var ve = Set[Int]()
		k := canon_ty_rec(module, MIR_TY_STRUCT_BASE + (si.to_uint32() or 0), vs, ve)
		struct_keys.append(k.clone())
		struct_ir_names.append(f"ms_s_{hash16(k)}")
	}

	var enum_keys = List[String]()
	var enum_ir_names = List[String]()

	for ei in 0..module.enums.length().to_int_wrapping() {
		var vs = Set[Int]()
		var ve = Set[Int]()
		k := canon_ty_rec(module, MIR_TY_ENUM_BASE + (ei.to_uint32() or 0), vs, ve)
		enum_keys.append(k.clone())
		enum_ir_names.append(f"ms_e_{hash16(k)}")
	}

	plan_stub := MirCguPlan(
		multi: multi, cgus: [], fn_symbols: [], fn_name_to_idx: Map[String, Int](),
		struct_keys: struct_keys.clone(), enum_keys: enum_keys.clone(),
		struct_ir_names: struct_ir_names.clone(), enum_ir_names: enum_ir_names.clone(),
		main_idx: -1
	)
	owners := compute_owner_files(module)
	n := module.funcs.length()
	var main_idx = -1
	var fn_name_to_idx = Map[String, Int]()
	var pass1 = List[String]()
	var stems = List[String]()
	var counts = Map[String, Int]()

	for i in 0..n {
		f := module.funcs[i]

		if f.is_extern or f.blocks.is_empty() {
			pass1.append("")
			stems.append("")
			continue
		}

		fn_name_to_idx[f.name.clone()] = i.to_int_wrapping()

		if f.name == "main" {
			main_idx = i.to_int_wrapping()
			pass1.append("ms_fn_main")
			stems.append("main")
			counts["ms_fn_main"] = (counts.get("ms_fn_main") or 0) + 1
			continue
		}

		owner_label := if owners[i] >= 0 and owners[i] < module.source_files.length().to_int_wrapping() {
			canonical_source_path(module.source_files[owners[i]])
		} else {
			"__glue"
		}
		stripped := strip_fn_counters(f.name)
		safe := safe_symbol_stem(stripped)
		var sig_parts = [owner_label, stripped, f.display.clone()]

		for p in 0..f.param_count.to_int() {
			if p < f.local_types.length().to_int_wrapping() {
				pv := if p < f.param_is_var.length().to_int_wrapping() and f.param_is_var[
					p
				] {
					"var:"
				} else {
					""
				}
				sig_parts.append(
					f"{pv}{cgu_type_key(module, plan_stub, f.local_types[p])}"
				)
			}
		}

		sig_parts.append(cgu_type_key(module, plan_stub, f.ret_type))
		if f.tail_callee >= 0 {
			sig_parts.append("tail")
		}

		sym := f"ms_fn_{safe}_{hash12(sig_parts.join("|"))}"
		pass1.append(sym.clone())
		stems.append(safe)

		prev := counts.get(sym) or 0
		counts[sym] = prev + 1
	}

	// Pass 2: disambiguate any Pass-1 collisions with normalized body hashing.
	var fn_symbols = pass1.clone()
	var groups = Map[String, List[Int]]()

	for i in 0..n {
		s := pass1[i]
		if s.is_empty() or (counts.get(s) or 0) <= 1 { continue }

		var grp = (groups.get(s) or []).clone()
		grp.append(i.to_int_wrapping())
		groups[s.clone()] = grp
	}

	for base_sym in groups.keys() {
		grp := groups[base_sym]
		var body_syms = Map[String, List[Int]]()

		for i in grp {
			bh := normalized_body_hash(module, plan_stub, pass1, module.funcs[i])
			sym2 := f"ms_fn_{stems[i]}_{hash12(f"{base_sym}|b|{bh}")}"
			var sub = (body_syms.get(sym2) or []).clone()
			sub.append(i)
			body_syms[sym2] = sub
		}

		for sym2 in body_syms.keys() {
			var sub = body_syms[sym2].clone()

			if sub.length() == 1 {
				fn_symbols[sub[0].to_uint64_wrapping()] = sym2.clone()
				continue
			}

			sub.sort(
				(a, b) => {
					sa := module.funcs[a].span
					sb := module.funcs[b].span

					if sa.file != sb.file {
						fa := sa.file.to_int()
						fb := sb.file.to_int()

						if (
							fa < module.source_files.length().to_int_wrapping()
							and fb < module.source_files.length().to_int_wrapping()
						) {
							fc := canonical_source_path(
								module.source_files[fa]
							).compare(canonical_source_path(module.source_files[fb]))
							if fc != 0 { return fc } } return fa - fb

					} if sa.start != sb.start {
						return (sa.start.to_int() - sb.start.to_int())
					} if sa.end != sb.end { return sa.end.to_int() - sb.end.to_int() } return (
						a - b
					)
				}
			)

			for rank in 0..sub.length().to_int_wrapping() {
				fn_symbols[sub[rank].to_uint64_wrapping()] = f"{sym2}_{rank}"
			}
		}
	}

	var cgus = List[MirCgu]()

	if not multi {
		var all_funcs = List[Int]()

		for i in 0..n {
			f := module.funcs[i]
			if not f.is_extern and not f.blocks.is_empty() {
				all_funcs.append(i.to_int_wrapping())
			}
		}

		cgus.append(build_single_cgu(
			module, "__ms_single", true, all_funcs, fn_symbols, fn_name_to_idx,
			struct_ir_names, enum_ir_names
		))
	} else {
		// CGU 0 is always `__ms_common` (entry wrapper, type descriptors, vtables,
		// shapes).
		cgus.append(MirCgu(
			name: "__ms_common", cgu_id: hash16("__ms_common"),
			table_symbol: f"ms_tables_{hash16("__ms_common")}", is_common: true,
			func_indices: [], local_files: [], file_map: Map[Int, Int](), ref_funcs: [],
			used_structs: [], used_enums: []
		))

		var glue_buckets = (0..GLUE_SHARDS).map(_k => List[Int]())
		var file_buckets = Map[String, List[Int]]()

		for i in 0..n {
			f := module.funcs[i]
			if f.is_extern or f.blocks.is_empty() { continue }

			o := owners[i]

			if o >= 0 and o < module.source_files.length().to_int_wrapping() {
				canon := canonical_source_path(module.source_files[o])
				var fl = (file_buckets.get(canon) or []).clone()
				fl.append(i.to_int_wrapping())
				file_buckets[canon] = fl
			} else {
				// Deterministic shard from canonical symbol hex prefix.
				h := fn_symbols[i].to_bytes()
				var acc = 0
				for k in 0..h.length().to_int_wrapping() {
					acc = (acc * 31 + h.get(k.to_uint64_wrapping()).to_int()) % 1000003
				}

				shard := acc % GLUE_SHARDS
				glue_buckets[shard].append(i.to_int_wrapping())
			}
		}

		for s in 0..GLUE_SHARDS {
			if glue_buckets[s].is_empty() { continue }

			cgus.append(build_single_cgu(
				module, f"__ms_glue_{s}", false, glue_buckets[s], fn_symbols,
				fn_name_to_idx, struct_ir_names, enum_ir_names
			))
		}

		var file_names = file_buckets.keys().clone()
		file_names.sort((a, b) => a.compare(b))
		for fname in file_names {
			cgus.append(build_single_cgu(
				module, fname, false, file_buckets[fname], fn_symbols, fn_name_to_idx,
				struct_ir_names, enum_ir_names
			))
		}
	}

	return MirCguPlan(
		multi: multi, cgus: cgus, fn_symbols: fn_symbols,
		fn_name_to_idx: fn_name_to_idx, struct_keys: struct_keys, enum_keys: enum_keys,
		struct_ir_names: struct_ir_names, enum_ir_names: enum_ir_names,
		main_idx: main_idx
	)
}
