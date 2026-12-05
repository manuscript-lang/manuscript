// Shape tables (src/abi/shape.h) for the types that reach a native reading a value by
// shape (`msstd_json_decode`, `msstd_json_stringify`). The image describes the layout
// this emitter gives the type in LLVM, so the runtime reads and builds ms1 values in
// place. See design/proposals/self-host-shape-tables.md.
import (
	MIR_TY_BOOL,
	MIR_TY_BYTES,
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

export fn map_or_set_idx(ty UInt32) Int {
	if ty >= MIR_TY_SET_BASE and ty < MIR_TY_PROMISE_BASE {
		return (ty - MIR_TY_SET_BASE).to_int()
	}
	return (ty - MIR_TY_MAP_BASE).to_int()
}

export fn type_desc_sym(ty UInt32) String {
	if ty == MIR_TY_STRING { return "@msrt_desc_string" }
	if ty == MIR_TY_BYTES { return "@msrt_desc_bytes" }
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

// `@.json_tree_ctor.N`: moves the payload the runtime parsed into the case `kind` of the
// value at `out`.
fn tree_ctor_ir(module MirModule, ty UInt32, var lines List[String]) Void {
	en := module.enums[(ty - MIR_TY_ENUM_BASE).to_int()]
	ety := f"%enum.{en.name}"
	lines.append(
		f"define internal i64 @.json_tree_ctor.{ty}(i64 %kind, ptr %payload, ptr %out) \{"
	)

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

export fn llvm_ty(module MirModule, ty UInt32) String {
	if ty >= MIR_TY_RESULT_BASE {
		ok_id := mir_result_ok(module, ty)
		err_id := mir_result_err(module, ty)
		ok_t := if ok_id == MIR_TY_VOID { "i8" } else { llvm_ty(module, ok_id) }
		err_t := if err_id == MIR_TY_VOID {
			"i8"
		} else if err_id == 0 {
			"%MsString"
		} else {
			llvm_ty(module, err_id)
		}
		return f"\{ i1, {ok_t}, {err_t} \}"
	}

	if is_boxed_opt(module, ty) { return "ptr" }

	if ty >= MIR_TY_NULLABLE_BASE {
		inner := ty - MIR_TY_NULLABLE_BASE
		return f"\{ i1, {if inner == MIR_TY_VOID { "i8" } else { llvm_ty(module, inner) }} \}"
	}

	if ty >= MIR_TY_FN_BASE { return "{ ptr, ptr }" }

	if ty >= MIR_TY_PROMISE_BASE {
		inner := module.promise_inners[(ty - MIR_TY_PROMISE_BASE).to_int()]
		ok_t := if inner == MIR_TY_VOID { "i8" } else { llvm_ty(module, inner) }
		err_t := if module.error_struct_ty != 0 {
			llvm_ty(module, module.error_struct_ty)
		} else {
			"%MsString"
		}
		return f"\{ i1, {ok_t}, {err_t} \}"
	}

	if ty >= MIR_TY_MAP_BASE { return "%MsMap" }
	if ty >= MIR_TY_LIST_BASE { return "%MsList" }

	if ty >= MIR_TY_ENUM_BASE {
		en := module.enums[(ty - MIR_TY_ENUM_BASE).to_int()]
		return if en.boxed { "ptr" } else { f"%enum.{en.name}" }
	}

	if ty == MIR_TY_VOID { return "void" }
	if ty == MIR_TY_BOOL { return "i1" }
	if ty == MIR_TY_STRING or ty == 15 { return "%MsString" }
	if ty == MIR_TY_BYTES { return "%MsList" }
	if ty == MIR_TY_INT8 or ty == MIR_TY_UINT8 { return "i8" }
	if ty == MIR_TY_INT16 or ty == MIR_TY_UINT16 { return "i16" }
	if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 { return "i32" }
	if ty == MIR_TY_FLOAT32 { return "float" }
	if ty == MIR_TY_FLOAT64 { return "double" }

	if ty >= MIR_TY_STRUCT_BASE {
		st := module.structs[(ty - MIR_TY_STRUCT_BASE).to_int()]
		if st.is_iface { return "{ ptr, ptr }" }

		return f"%struct.{st.name}"
	}

	return "i64"
}

fn bytes_literal(bytes List[Int]) String {
	digits := "0123456789ABCDEF"
	parts := bytes.map(
		v => f"\\{digits.slice(v / 16, v / 16 + 1)}{digits.slice(v % 16, v % 16 + 1)}"
	)
	return parts.join("")
}

// The module-level IR of the shape table `@.shape.{ty}`: the image, the descriptor
// hooks, and the table. `opts` collects
// nullable descriptors (`@.desc_opt.N`) that the caller emits once.
export fn shape_table_ir(
	module MirModule,
	ty UInt32,
	var opts Map[UInt32, Layout],
	var ctors Map[UInt32, Bool],
	var lines List[String],
) Void {
	var b = ShapeBuild()
	root := shape_of(module, b, ty)
	bytes := image_bytes(b, root)
	lines.append(
		f"@.shape.image.{ty} = private unnamed_addr constant [{bytes.length()} x i8] c\"{bytes_literal(bytes)}\", align 8"
	)

	var entries = List[String]()

	for at in 0..b.shapes.length() {
		var sym = "null"

		if wants_descriptor(b, at) and not is_scalar_kind(b.shapes[at].kind) {
			t := b.types[at]

			if t >= MIR_TY_NULLABLE_BASE and t < MIR_TY_RESULT_BASE {
				opts[t] = layout_of(module, t)
				sym = f"@.desc_opt.{t}"
			} else if (
				b.shapes[at].kind == SK_LIST
				or b.shapes[at].kind == SK_MAP
				or b.shapes[at].kind == SK_SET
				or b.shapes[at].kind == SK_RECORD
				or b.shapes[at].kind == SK_ALTERNATIVE
			) {
				sym = type_desc_sym(t)
			}
		}

		t := b.types[at]
		th := shape_text_hook(module, t)
		jh := shape_json_hook(module, t)
		text_sym := if th != 0 {
			f"@ms_fn_{module.funcs[th.to_int() - 1].name}"
		} else {
			"null"
		}
		json_sym := if jh != 0 {
			f"@ms_fn_{module.funcs[jh.to_int() - 1].name}"
		} else {
			"null"
		}
		ctor := if (b.shapes[at].flags / 16) % 2 == 1 {
			f"@.json_tree_ctor.{t}"
		} else {
			"null"
		}
		entries.append(
			f"[5 x ptr] [ptr {sym}, ptr {text_sym}, ptr {json_sym}, ptr null, ptr {ctor}]"
		)

		if ctor != "null" and not ctors.contains(t) {
			ctors[t] = true
			tree_ctor_ir(module, t, lines)
		}
	}

	lines.append(
		f"@.shape.hooks.{ty} = private unnamed_addr constant [{entries.length()} x [5 x ptr]] [{entries.join(", ")}]"
	)

	var defaults = "null"
	var slots = List[String]()

	for mi in 0..b.members.length() {
		thunk := b.members[mi].thunk

		if thunk == 0 {
			slots.append("ptr null")
			continue
		}

		fn_name := module.funcs[thunk - 1].name
		fty := llvm_ty(module, b.types[b.members[mi].shape])
		lines.append(
			f"define internal void @.shape_default.{ty}.{mi}(ptr %out, ptr %rec) \{"
		)
		lines.append(f"  %v = call {fty} @ms_fn_{fn_name}()")
		lines.append(f"  store {fty} %v, ptr %out")
		lines.append("  ret void")
		lines.append("}")
		slots.append(f"ptr @.shape_default.{ty}.{mi}")
	}

	if slots.any(sl => sl != "ptr null") {
		defaults = f"@.shape.defaults.{ty}"
		lines.append(
			f"@.shape.defaults.{ty} = private unnamed_addr constant [{slots.length()} x ptr] [{slots.join(", ")}]"
		)
	}

	lines.append(
		f"@.shape.{ty} = private unnamed_addr constant \{ ptr, ptr, ptr \} \{ ptr @.shape.image.{ty}, ptr @.shape.hooks.{ty}, ptr {defaults} \}"
	)
}
