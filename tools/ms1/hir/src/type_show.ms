// A type as source writes it, for tools that show types to people (hover, hints).
import (
	HirModule from "./hir.ms",
	enum_idx,
	fn_ty_idx,
	is_enum_ty,
	is_fn_ty,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_promise_ty,
	is_result_ty,
	is_set_ty,
	is_struct_ty,
	list_idx,
	map_idx,
	nullable_inner,
	promise_idx,
	result_idx,
	set_idx,
	struct_idx,
	type_display from "./types.ms",
)

// The name a declared type is written with: the checker prefixes it with its module
// (`m0__Box`) and suffixes an instance with its arguments (`__M3`).
export fn declared_name(name &String) String {
	var shown = name.clone()

	if shown.starts_with("m") {
		marker := shown.index_of("__")
		if marker != null and marker > 1 {
			if shown.slice(1, marker).parse_int() != null {
				shown = shown.slice(marker + 2, shown.length()).clone()
			}
		}
	}

	cut := shown.index_of("__M")
	if cut != null { shown = shown.slice(0, cut).clone() }
	return shown
}

// A declared type with the arguments of its instance: `Box__M3_4` is
// `Box[Int, String]`.
fn instance_show(hir &HirModule, name &String) String {
	shown := declared_name(name)
	cut := name.index_of("__M")
	if cut == null { return shown }

	var args = List[String]()

	for part in name.slice(cut + 3, name.length()).split("_") {
		id := part.parse_int()
		if id == null { return shown }

		args.append(type_show(hir, id.to_uint32() or 0))
	}

	return f"{shown}[{args.join(", ")}]"
}

export fn type_show(hir &HirModule, ty UInt32) String {
	if is_result_ty(ty) {
		ri := result_idx(ty)

		if ri < hir.result_oks.length().to_int_wrapping() {
			ok_s := type_show(hir, hir.result_oks[ri])
			err_ty := hir.result_errs[ri]
			if (
				err_ty == hir.error_struct_ty
				or (
					is_struct_ty(err_ty)
					and declared_name(hir.structs[struct_idx(err_ty)].name) == "Error"
				)
			) {
				return f"{ok_s}!"
			}

			return f"Result[{ok_s}, {type_show(hir, err_ty)}]"
		}

		return "Result"
	}

	if is_nullable_ty(ty) { return f"{type_show(hir, nullable_inner(ty))}?" }
	if is_struct_ty(ty) {
		return instance_show(hir, hir.structs[struct_idx(ty)].name)
	}
	if is_enum_ty(ty) { return instance_show(hir, hir.enums[enum_idx(ty)].name) }
	if is_list_ty(ty) {
		return f"List[{type_show(hir, hir.list_elems[list_idx(ty)])}]"
	}
	if is_set_ty(ty) { return f"Set[{type_show(hir, hir.map_keys[set_idx(ty)])}]" }
	if is_promise_ty(ty) {
		return f"Promise[{type_show(hir, hir.promise_inners[promise_idx(ty)])}]"
	}

	if is_map_ty(ty) {
		i := map_idx(ty)
		return f"Map[{type_show(hir, hir.map_keys[i])}, {type_show(hir, hir.map_vals[i])}]"
	}

	if is_fn_ty(ty) {
		i := fn_ty_idx(ty)
		vars := hir.fn_sig_param_vars[i]
		has_modes := i < hir.fn_sig_param_modes.length().to_int_wrapping()
		shown := hir.fn_sig_params[i]
		var params List[String] = []

		for k in 0..shown.length().to_int_wrapping() {
			mode := if has_modes and k < hir.fn_sig_param_modes[i].length().to_int_wrapping() {
				hir.fn_sig_param_modes[i][k]
			} else {
				0
			}
			mark := if k < vars.length().to_int_wrapping() and vars[k] {
				"var "
			} else if mode == 1 {
				"move "
			} else if mode == 2 {
				"hold "
			} else {
				""
			}
			params.append(mark + type_show(hir, shown[k]))
		}

		ret_prefix := if (
			i < hir.fn_sig_ret_borrows.length().to_int_wrapping()
			and hir.fn_sig_ret_borrows[i]
		) {
			"&"
		} else {
			""
		}
		return f"fn({params.join(", ")}) {ret_prefix}{type_show(hir, hir.fn_sig_rets[i])}"
	}

	return type_display(ty)
}
