// How each function takes its parameters and returns its result
// (src/tooling/views.c, views_custom.c, facts.c).
import (
	closer_types from "./lint_types.ms",
	MapModel from "./map_facts.ms",
	HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	enum_idx, is_enum_ty from "@hir/types.ms",
	is_copy_type from "@own/facts.ms",
)

// Whether a value of `ty` is duplicated implicitly: a scalar, or an enum whose
// payloads all are.
fn copies(hir &HirModule, ty UInt32, var seen &List[UInt32]) Bool {
	if is_copy_type(ty) { return true }
	if not is_enum_ty(ty) or seen.contains(ty) { return false }

	seen.append(ty)
	for fields in hir.enums[enum_idx(ty)].case_field_types {
		for field in fields {
			if not copies(hir, field, seen) { return false }
		}
	}
	return true
}

fn base_name(ty &String) String {
	cut := ty.index_of("[") or ty.length()
	return ty.slice(0, cut).clone()
}

// Gives each callable of `model` how its parameters are taken, whether its result looks
// at a value, and how many resources it closes at scope end. `paths` names each module
// of the checked project as the facts do (empty for one outside the project).
export fn attach_ownership(
	var model &MapModel, hir &HirModule, paths &List[String]
) Void {
	closers := closer_types(hir)

	for func in hir.funcs {
		file := func.span.file.to_int()
		if file >= paths.length().to_int_wrapping() or paths[file].is_empty() {
			continue
		}

		var at = -1

		for i in 0..model.facts.length().to_int_wrapping() {
			f := model.facts[i]
			if (
				f.file == paths[file] and f.from == func.span.start.to_int()
				and (f.kind == "fn" or f.kind == "method")
			) {
				at = i
			}
		}

		if at < 0 { continue }

		// A method's first checker parameter is its receiver.
		skip := if model.facts[at].kind == "method" { 1 } else { 0 }

		for i in 0..model.facts[at].slots.length().to_int_wrapping() {
			param := i + skip
			if param >= func.param_types.length().to_int_wrapping() { continue }

			var seen = List[UInt32]()
			model.facts[at].slots[i].mode = if copies(
				hir, func.param_types[param], seen
			) {
				"copy"
			} else if param < func.param_modes.length().to_int_wrapping() and func.param_modes[
				param
			] == 1 {
				"move"
			} else if param < func.param_modes.length().to_int_wrapping() and func.param_modes[
				param
			] == 2 {
				"hold"
			} else {
				"borrow"
			}
		}

		model.facts[at].result_borrow = func.ret_borrow

		var scopes = 0
		for local in func.param_names.length()..func.local_types.length() {
			if closers.contains(base_name(type_show(hir, func.local_types[local]))) {
				scopes += 1
			}
		}
		model.facts[at].scopes = scopes
	}
}
