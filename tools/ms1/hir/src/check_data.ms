// Whether a type is Data, a value that crosses a process or a file as plain data, and
// C's words when it is not. Port of the Data part of src/compiler/check/properties.c;
// see design/proposals/self-hosted-bound-checking.md. A type this checker cannot tell
// is opaque or a runtime handle counts as Data.
import (
	Checker from "./check_state.ms",
	declared_name, type_show from "./type_show.ms",
	TY_NEVER,
	TY_STRING,
	enum_idx,
	is_enum_ty,
	is_fn_ty,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_set_ty,
	is_struct_ty,
	nullable_inner,
	struct_idx from "./types.ms",
	AST_NONE from "@syntax/ast.ms",
)

// Why a type is not Data: the part that blocks it, what it is, and the field path to
// it (empty for the type itself).
export type DataBlocker {
	part UInt32
	what, fix, path String
}

fn blocker(part UInt32, what, fix, path &String) DataBlocker {
	return DataBlocker(
		part: part, what: what.clone(), fix: fix.clone(), path: path.clone()
	)
}

// Walks the fields `types` (named `names`, joined to `path` with dots) of an owner.
fn blocked_field(
	var cx &Checker, types &List[UInt32], names &List[String], path &String,
	seen &List[UInt32]
) DataBlocker? {
	for i in 0..types.length().to_int_wrapping() {
		below := if path.is_empty() { names[i].clone() } else { f"{path}.{names[i]}" }
		found := data_walk(cx, types[i], below, seen)
		if found != null { return found }
	}

	return null
}

fn data_walk(
	var cx &Checker, ty UInt32, path &String, seen &List[UInt32]
) DataBlocker? {
	if cx.has_error_ty(ty) { return null }
	if cx.is_free_type_variable(ty) {
		return blocker(ty, "a type parameter with no Data bound", "", path)
	}
	if ty == TY_NEVER {
		return blocker(ty, "Never, which has no value", "use Void or a real type", path)
	}
	if is_fn_ty(ty) {
		return blocker(
			ty, "a function", "send the data the function would compute", path
		)
	}
	if is_list_ty(ty) { return data_walk(cx, cx.list_elem(ty), path, seen) }
	if is_nullable_ty(ty) { return data_walk(cx, nullable_inner(ty), path, seen) }
	if is_map_ty(ty) and cx.map_key(ty) == TY_STRING {
		return data_walk(cx, cx.map_val(ty), path, seen)
	}
	if is_map_ty(ty) or is_set_ty(ty) {
		return blocker(
			ty, "a Set or a Map whose key is not a String, which has no portable form",
			"send a List, a Map[String, T], or a JsonValue object", path
		)
	}

	if is_struct_ty(ty) {
		sid := struct_idx(ty)
		if sid < 0 or sid >= cx.hir.structs.length().to_int_wrapping() { return null }

		st := cx.hir.structs[sid].clone()

		if st.is_iface {
			if st.is_data or declared_name(st.name) == "Data" { return null }
			if (
				sid < cx.struct_decl_nodes.length().to_int_wrapping()
				and cx.struct_decl_nodes[sid] == AST_NONE
			) {
				return blocker(ty, "a type parameter with no Data bound", "", path)
			}

			return blocker(
				ty, "an interface value", "send the plain data behind it", path
			)
		}

		if st.is_foreign {
			return blocker(ty, "a C pointer", "send the values it points at", path)
		}
		if st.is_opaque {
			return blocker(
				ty, "opaque", "return a plain value from the module that declares it",
				path
			)
		}
		if cx.resource_close_fn(ty) != null {
			return blocker(
				ty, "a resource (Closeable)",
				"send a path or an id and reopen it on the other side", path
			)
		}
		if st.is_data or seen.contains(ty) or has_own_method(cx, ty, "to_json") {
			return null
		}

		var below = seen.clone()
		below.append(ty)
		return blocked_field(cx, st.field_types, st.field_names, path, below)
	}

	if is_enum_ty(ty) {
		eid := enum_idx(ty)
		if eid < 0 or eid >= cx.hir.enums.length().to_int_wrapping() { return null }

		en := cx.hir.enums[eid].clone()
		if en.is_opaque {
			return blocker(
				ty, "opaque", "return a plain value from the module that declares it",
				path
			)
		}
		if cx.resource_close_fn(ty) != null {
			return blocker(
				ty, "a resource (Closeable)",
				"send a path or an id and reopen it on the other side", path
			)
		}
		if en.is_data or seen.contains(ty) or has_own_method(cx, ty, "to_json") {
			return null
		}

		var below = seen.clone()
		below.append(ty)
		return blocked_field(cx, en.flat_field_types, en.flat_field_names, path, below)
	}

	return null
}

// Whether `ty` declares `method` itself.
fn has_own_method(var cx &Checker, ty UInt32, method &String) Bool {
	shown := type_show(cx.hir, ty)
	return cx.fn_names().any(k => k.ends_with(f"{shown}__{method}"))
}

// The part of `ty` that keeps it from being Data, or null when it is Data.
export fn data_blocker(var cx &Checker, ty UInt32) DataBlocker? {
	return data_walk(cx, ty, "", [])
}

// "X does not satisfy Data; ..." for the blocker of `ty`.
export fn data_message(var cx &Checker, ty UInt32, why &DataBlocker) String {
	shown := type_show(cx.hir, ty)
	part := type_show(cx.hir, why.part)
	where := if why.path.is_empty() {
		"it is "
	} else {
		f"field {why.path} is {part}, "
	}
	fix := if why.fix.is_empty() {
		f"add `{part}: Data` to the type parameter"
	} else {
		why.fix.clone()
	}
	return f"{shown} does not satisfy Data; {where}{why.what}; {fix}"
}
