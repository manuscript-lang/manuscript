// Shape tables (src/abi/shape.h) for the types that reach a native reading a value by
// shape (`msstd_json_decode`, `msstd_json_stringify`). The image describes the layout
// this emitter gives the type in LLVM, so the runtime reads and builds ms1 values in
// place. See design/proposals/self-host-shape-tables.md.
import (
	MirCguPlan,
	cgu_drop_enum_sym,
	cgu_drop_struct_sym,
	cgu_enum_unit_sym,
	cgu_fn_symbol_by_name,
	cgu_shape_sym,
	cgu_sort_cmp_sym,
	cgu_tree_ctor_sym,
	cgu_type_desc_sym,
	cgu_vtable_sym,
	empty_cgu_plan from "@mir/cgu.ms",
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
	MirModule,
	is_boxed_opt,
	mir_is_bytes,
	mir_result_err,
	mir_result_ok from "@mir/mir.ms",
	Layout,
	SK_ALTERNATIVE,
	SK_LIST,
	SK_MAP,
	SK_RECORD,
	SK_SET,
	ShapeBuild,
	image_bytes,
	is_scalar_kind,
	layout_of,
	shape_json_hook,
	shape_of,
	shape_text_hook,
	wants_descriptor from "@mir/shape_image.ms",
)

// Symbol naming context: single-unit mode uses legacy module-private names; multi-CGU
// mode uses order-independent canonical names from `MirCguPlan`.
// `plan` is non-optional so helpers borrow `ctx.plan` directly without cloning it on
// every lookup.
export type EmitCtx {
	multi Bool
	plan MirCguPlan
	has_boxed_index Bool = false
	boxed_ifaces Set[Int] = Set[Int]()
	has_fn_index Bool = false
}

export fn emit_ctx_single() EmitCtx => EmitCtx(multi: false, plan: empty_cgu_plan())

export fn emit_ctx_single_indexed(
	fn_name_to_idx Map[String, Int], boxed_ifaces Set[Int]
) EmitCtx => EmitCtx(
	multi: false,
	plan: MirCguPlan(
		multi: false, cgus: [], fn_symbols: [], fn_name_to_idx: fn_name_to_idx,
		struct_keys: [], enum_keys: [], struct_ir_names: [], enum_ir_names: [],
		main_idx: -1
	),
	has_boxed_index: true,
	boxed_ifaces: boxed_ifaces,
	has_fn_index: true,
)

export fn emit_ctx_multi(plan &MirCguPlan) EmitCtx => EmitCtx(
	multi: true,
	plan: MirCguPlan(
		multi: plan.multi, cgus: [], fn_symbols: plan.fn_symbols.clone(),
		fn_name_to_idx: plan.fn_name_to_idx.clone(),
		struct_keys: plan.struct_keys.clone(), enum_keys: plan.enum_keys.clone(),
		struct_ir_names: plan.struct_ir_names.clone(),
		enum_ir_names: plan.enum_ir_names.clone(), main_idx: plan.main_idx
	),
	has_fn_index: true,
)

export fn emit_ctx_multi_indexed(
	plan &MirCguPlan, boxed_ifaces Set[Int]
) EmitCtx => EmitCtx(
	multi: true,
	plan: MirCguPlan(
		multi: plan.multi, cgus: [], fn_symbols: plan.fn_symbols.clone(),
		fn_name_to_idx: plan.fn_name_to_idx.clone(),
		struct_keys: plan.struct_keys.clone(), enum_keys: plan.enum_keys.clone(),
		struct_ir_names: plan.struct_ir_names.clone(),
		enum_ir_names: plan.enum_ir_names.clone(), main_idx: plan.main_idx
	),
	has_boxed_index: true,
	boxed_ifaces: boxed_ifaces,
	has_fn_index: true,
)

export fn ctx_struct_name(ctx &EmitCtx, module &MirModule, si Int) String {
	if (
		ctx.multi and si >= 0
		and si < ctx.plan.struct_ir_names.length().to_int_wrapping()
	) {
		return ctx.plan.struct_ir_names[si].clone()
	}
	return module.structs[si].name.clone()
}

export fn ctx_enum_name(ctx &EmitCtx, module &MirModule, ei Int) String {
	if ctx.multi and ei >= 0 and ei < ctx.plan.enum_ir_names.length().to_int_wrapping() {
		return ctx.plan.enum_ir_names[ei].clone()
	}
	return module.enums[ei].name.clone()
}

export fn ctx_fn_sym(ctx &EmitCtx, module &MirModule, f_idx Int) String {
	if (
		ctx.multi and f_idx >= 0
		and f_idx < ctx.plan.fn_symbols.length().to_int_wrapping()
	) {
		sym := ctx.plan.fn_symbols[f_idx]
		if not sym.is_empty() { return f"@{sym}" }
	}

	return f"@ms_fn_{module.funcs[f_idx].name}"
}

export fn ctx_fn_sym_by_name(ctx &EmitCtx, name &String) String {
	if ctx.multi {
		found := cgu_fn_symbol_by_name(ctx.plan, name)
		if found != null and not found.is_empty() { return f"@{found}" }
	}

	return f"@ms_fn_{name}"
}

export fn ctx_vtable_sym(ctx &EmitCtx, module &MirModule, cty, isid UInt32) String {
	if ctx.multi { return f"@{cgu_vtable_sym(module, ctx.plan, cty, isid)}" }
	return f"@.vtable.{cty}.{isid}"
}

export fn ctx_shape_sym(ctx &EmitCtx, module &MirModule, st UInt32) String {
	if ctx.multi { return f"@{cgu_shape_sym(module, ctx.plan, st)}" }
	return f"@.shape.{st}"
}

export fn ctx_enum_unit_sym(ctx &EmitCtx, ei, ci Int) String {
	if ctx.multi { return f"@{cgu_enum_unit_sym(ctx.plan, ei, ci)}" }
	return f"@.enum_unit.{ei}.{ci}"
}

export fn ctx_sort_cmp_sym(ctx &EmitCtx, module &MirModule, et UInt32) String {
	if ctx.multi { return f"@{cgu_sort_cmp_sym(module, ctx.plan, et)}" }
	return f"@.sortcmp.{et}"
}

export fn ctx_sort_key(ctx &EmitCtx, module &MirModule, et UInt32, g_idx Int) String {
	if ctx.multi {
		sc := cgu_sort_cmp_sym(module, ctx.plan, et)
		eh := if sc.length() > 9 {
			sc.slice(9, sc.length())
		} else {
			f"{et}"
		}
		gsym := if g_idx >= 0 and g_idx < ctx.plan.fn_symbols.length().to_int_wrapping() {
			ctx.plan.fn_symbols[g_idx].clone()
		} else {
			f"{g_idx}"
		}
		return f"{eh}.{gsym}"
	}

	return f"{et}.{g_idx}"
}

export fn ctx_drop_struct_sym(ctx &EmitCtx, si Int) String {
	if ctx.multi { return f"@{cgu_drop_struct_sym(ctx.plan, si)}" }
	return f"@.drop_struct.{si}"
}

export fn ctx_drop_enum_sym(ctx &EmitCtx, ei Int) String {
	if ctx.multi { return f"@{cgu_drop_enum_sym(ctx.plan, ei)}" }
	return f"@.drop_enum.{ei}"
}

export fn map_or_set_idx(ty UInt32) Int {
	if ty >= MIR_TY_SET_BASE and ty < MIR_TY_PROMISE_BASE {
		return (ty - MIR_TY_SET_BASE).to_int()
	}
	return (ty - MIR_TY_MAP_BASE).to_int()
}

export fn type_desc_sym(ty UInt32) String {
	if ty == MIR_TY_STRING { return "@msrt_desc_string" }
	if mir_is_bytes(ty) { return "@msrt_desc_bytes" }
	if ty == MIR_TY_BOOL { return "@msrt_desc_bool" }
	if ty == MIR_TY_FLOAT64 { return "@msrt_desc_float" }
	if ty == MIR_TY_FLOAT32 { return "@msrt_desc_float32" }
	if ty == MIR_TY_INT8 or ty == MIR_TY_UINT8 { return "@.desc_i8" }
	if ty == MIR_TY_INT16 or ty == MIR_TY_UINT16 { return "@.desc_i16" }
	if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 { return "@.desc_i32" }
	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_PROMISE_BASE {
		return f"@.desc_map.{map_or_set_idx(ty)}"
	}
	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		return f"@.desc_list.{ty - MIR_TY_LIST_BASE}"
	}
	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		return f"@.desc_enum.{ty - MIR_TY_ENUM_BASE}"
	}
	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		return f"@.desc_struct.{ty - MIR_TY_STRUCT_BASE}"
	}
	if ty == MIR_TY_INT or ty == MIR_TY_UINT64 { return "@msrt_desc_int" }

	// Every other type (function, nullable, result, promise, void) is described by a
	// constant `emit_type_descs` defines from its layout.
	return f"@.desc_t.{ty}"
}

export fn ctx_type_desc_sym(ctx &EmitCtx, module &MirModule, ty UInt32) String {
	if ctx.multi { return f"@{cgu_type_desc_sym(module, ctx.plan, ty)}" }
	return type_desc_sym(ty)
}

export fn ctx_tree_ctor_sym(ctx &EmitCtx, module &MirModule, ty UInt32) String {
	if ctx.multi { return f"@{cgu_tree_ctor_sym(module, ctx.plan, ty)}" }
	return f"@.json_tree_ctor.{ty}"
}

// `@.json_tree_ctor.N` (or canonical `@ms_jtc_<hash>` in multi-CGU): moves the payload
// the runtime parsed into the case `kind` of the value at `out`.
export fn tree_ctor_ir(
	module &MirModule, ty UInt32, ctx &EmitCtx, var lines &List[String]
) Void {
	ei := (ty - MIR_TY_ENUM_BASE).to_int()
	en := module.enums[ei]
	ety := f"%enum.{ctx_enum_name(ctx, module, ei)}"
	linkage := if ctx.multi { "" } else { "internal " }
	sym := ctx_tree_ctor_sym(ctx, module, ty)
	lines.append(f"define {linkage}i64 {sym}(i64 %kind, ptr %payload, ptr %out) \{")

	targets := (0..6).map(c => f"i64 {c}, label %c{c}")
	lines.append(f"  switch i64 %kind, label %c0 [{targets.join(" ")}]")

	for c in 0..6 {
		lines.append(f"c{c}:")

		if c == 0 {
			lines.append(f"  %e{c} = insertvalue {ety} zeroinitializer, i64 0, 0")
		} else {
			fty := en.flat_field_types[c - 1]

			if fty == MIR_TY_BOOL {
				lines.append(f"  %b{c} = load i8, ptr %payload")
				lines.append(f"  %v{c} = icmp ne i8 %b{c}, 0")
				lines.append(f"  %t{c} = insertvalue {ety} zeroinitializer, i64 {c}, 0")
				lines.append(f"  %e{c} = insertvalue {ety} %t{c}, i1 %v{c}, {c}")
			} else {
				lty := if fty == MIR_TY_STRING {
					"%MsString"
				} else if fty >= MIR_TY_MAP_BASE {
					"%MsMap"
				} else {
					"%MsList"
				}
				lines.append(f"  %v{c} = load {lty}, ptr %payload")
				lines.append(f"  %t{c} = insertvalue {ety} zeroinitializer, i64 {c}, 0")
				lines.append(f"  %e{c} = insertvalue {ety} %t{c}, {lty} %v{c}, {c}")
			}
		}

		lines.append(f"  store {ety} %e{c}, ptr %out")
		lines.append("  ret i64 0")
	}

	lines.append("}")
}

export fn llvm_ty_ctx(ctx &EmitCtx, module &MirModule, ty UInt32) String {
	if is_boxed_opt(module, ty) { return "ptr" }

	if ty >= MIR_TY_NULLABLE_BASE {
		inner := ty - MIR_TY_NULLABLE_BASE
		return f"\{ i1, {if inner == MIR_TY_VOID { "i8" } else { llvm_ty_ctx(ctx, module, inner) }} \}"
	}

	if ty >= MIR_TY_RESULT_BASE {
		ok_id := mir_result_ok(module, ty)
		err_id := mir_result_err(module, ty)
		ok_t := if ok_id == MIR_TY_VOID { "i8" } else { llvm_ty_ctx(ctx, module, ok_id) }
		err_t := if err_id == MIR_TY_VOID {
			"i8"
		} else if err_id == 0 {
			"%MsString"
		} else {
			llvm_ty_ctx(ctx, module, err_id)
		}
		return f"\{ i1, {ok_t}, {err_t} \}"
	}

	if ty >= MIR_TY_FN_BASE { return "{ ptr, ptr }" }

	if ty >= MIR_TY_PROMISE_BASE {
		inner := module.promise_inners[(ty - MIR_TY_PROMISE_BASE).to_int()]
		ok_t := if inner == MIR_TY_VOID { "i8" } else { llvm_ty_ctx(ctx, module, inner) }
		err_t := if module.error_struct_ty != 0 {
			llvm_ty_ctx(ctx, module, module.error_struct_ty)
		} else {
			"%MsString"
		}
		return f"\{ i1, {ok_t}, {err_t} \}"
	}

	if ty >= MIR_TY_MAP_BASE { return "%MsMap" }
	if ty >= MIR_TY_LIST_BASE { return "%MsList" }

	if ty >= MIR_TY_ENUM_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		en := module.enums[ei]
		return if en.boxed { "ptr" } else { f"%enum.{ctx_enum_name(ctx, module, ei)}" }
	}

	if ty == MIR_TY_VOID { return "void" }
	if ty == MIR_TY_BOOL { return "i1" }
	if ty == MIR_TY_STRING or ty == 15 { return "%MsString" }
	if mir_is_bytes(ty) { return "%MsList" }
	if ty == MIR_TY_INT8 or ty == MIR_TY_UINT8 { return "i8" }
	if ty == MIR_TY_INT16 or ty == MIR_TY_UINT16 { return "i16" }
	if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 { return "i32" }
	if ty == MIR_TY_FLOAT32 { return "float" }
	if ty == MIR_TY_FLOAT64 { return "double" }

	if ty >= MIR_TY_STRUCT_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		st := module.structs[si]
		if st.is_iface { return "{ ptr, ptr }" }

		return f"%struct.{ctx_struct_name(ctx, module, si)}"
	}

	return "i64"
}

export fn llvm_ty(module &MirModule, ty UInt32) String => llvm_ty_ctx(
	emit_ctx_single(), module, ty
)

fn bytes_literal(bytes &List[Int]) String {
	digits := "0123456789ABCDEF"
	parts := bytes.map(
		v => f"\\{digits.slice((v / 16).to_uint64_wrapping(), (v / 16 + 1).to_uint64_wrapping())}{digits.slice((v % 16).to_uint64_wrapping(), (v % 16 + 1).to_uint64_wrapping())}"
	)
	return parts.join("")
}

// The module-level IR of the shape table for `ty`: the image, the descriptor hooks, and
// the table. In multi-CGU mode, emits with external linkage under `ctx_shape_sym` and
// uses canonical `ctx_type_desc_sym` for all descriptors.
export fn shape_table_ir_ctx(
	ctx &EmitCtx, module &MirModule, ty UInt32, var opts &Map[UInt32, Layout],
	var ctors &Map[UInt32, Bool], var wrappers &Set[String], var lines &List[String]
) Void {
	var b = ShapeBuild()
	root := shape_of(module, b, ty)
	bytes := image_bytes(b, root)
	tbl_sym := ctx_shape_sym(ctx, module, ty)
	stem := if ctx.multi {
		tbl_sym.slice(1, tbl_sym.length())
	} else {
		f"{ty}"
	}
	lines.append(
		f"@.shape.image.{stem} = private unnamed_addr constant [{bytes.length()} x i8] c\"{bytes_literal(bytes)}\", align 8"
	)

	var entries = List[String]()

	for at in 0..b.shapes.length().to_int_wrapping() {
		var sym = "null"

		if wants_descriptor(b, at) and not is_scalar_kind(b.shapes[at].kind) {
			t := b.types[at]

			if t >= MIR_TY_NULLABLE_BASE {
				opts[t] = layout_of(module, t)
				sym = if ctx.multi {
					ctx_type_desc_sym(ctx, module, t)
				} else {
					f"@.desc_opt.{t}"
				}
			} else if (
				b.shapes[at].kind == SK_LIST or b.shapes[at].kind == SK_MAP
				or b.shapes[at].kind == SK_SET or b.shapes[at].kind == SK_RECORD
				or b.shapes[at].kind == SK_ALTERNATIVE
			) {
				sym = ctx_type_desc_sym(ctx, module, t)
			}
		}

		t := b.types[at]
		th := shape_text_hook(module, t)
		jh := shape_json_hook(module, t)
		text_sym := if th != 0 {
			ctx_fn_sym(ctx, module, th.to_int() - 1)
		} else {
			"null"
		}
		json_sym := if jh != 0 {
			ctx_fn_sym(ctx, module, jh.to_int() - 1)
		} else {
			"null"
		}
		ctor := if (b.shapes[at].flags / 16) % 2 == 1 {
			ctx_tree_ctor_sym(ctx, module, t)
		} else {
			"null"
		}
		entries.append(
			f"[5 x ptr] [ptr {sym}, ptr {text_sym}, ptr {json_sym}, ptr null, ptr {ctor}]"
		)

		if ctor != "null" and not ctors.contains(t) {
			ctors[t] = true
			tree_ctor_ir(module, t, ctx, lines)
		}
	}

	lines.append(
		f"@.shape.hooks.{stem} = private unnamed_addr constant [{entries.length()} x [5 x ptr]] [{entries.join(", ")}]"
	)

	var defaults = "null"
	var slots = List[String]()

	for mi in 0..b.members.length().to_int_wrapping() {
		thunk := b.members[mi].thunk

		if thunk == 0 {
			slots.append("ptr null")
			continue
		}

		// One wrapper per default function, shared by every table that names it: a
		// table repeats the members of the tables nested in it, so a per-table
		// wrapper made the object grow with the square of the type graph.
		fn_sym := ctx_fn_sym(ctx, module, thunk - 1)
		wrapper := f".shape_default.{thunk - 1}"

		if not wrappers.contains(wrapper) {
			wrappers.add(wrapper.clone())

			fty := llvm_ty_ctx(ctx, module, b.types[b.members[mi].shape])
			lines.append(f"define internal void @{wrapper}(ptr %out, ptr %rec) \{")
			lines.append(f"  %v = call {fty} {fn_sym}(ptr %rec)")
			lines.append(f"  store {fty} %v, ptr %out")
			lines.append("  ret void")
			lines.append("}")
		}

		slots.append(f"ptr @{wrapper}")
	}

	if slots.any(sl => sl != "ptr null") {
		defaults = f"@.shape.defaults.{stem}"
		lines.append(
			f"@.shape.defaults.{stem} = private unnamed_addr constant [{slots.length()} x ptr] [{slots.join(", ")}]"
		)
	}

	linkage := if ctx.multi { "" } else { "private " }
	lines.append(
		f"{tbl_sym} = {linkage}unnamed_addr constant \{ ptr, ptr, ptr \} \{ ptr @.shape.image.{stem}, ptr @.shape.hooks.{stem}, ptr {defaults} \}"
	)
}

export fn shape_table_ir(
	module &MirModule, ty UInt32, var opts &Map[UInt32, Layout],
	var ctors &Map[UInt32, Bool], var lines &List[String]
) Void {
	var wrappers = Set[String]()
	shape_table_ir_ctx(emit_ctx_single(), module, ty, opts, ctors, wrappers, lines)
}
