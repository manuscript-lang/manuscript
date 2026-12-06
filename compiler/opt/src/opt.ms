// Batched parallel two-pass MIR optimizer (forward fold + backward CFG/DCE
// sweep + bottom-up direct call inlining + safe dead-function body pruning).
import (
	Promise, promise from "@std/concurrency/promise.ms",

	dead_code_sweep from "./dce.ms",
	forward_fold from "./forward.ms",
	inline_module, prune_dead_funcs from "./inline.ms",
	range_elide_func from "./range.ms",
	specialize_int_sorts from "./sort_order.ms",
	view_splits from "./splitview.ms",
	grow_strings from "./strgrow.ms",
	fuse_string_joins from "./strjoin.ms",
	add_iface_thunks, drop_uninlined_thunks from "./thunks.ms",
	MirEnum, MirFunc, MirModule, mir_func_new from "@mir/mir.ms",
)

OPT_MIN_PARALLEL Int := 16
OPT_MAX_WORKERS Int := 8

type IndexedFunc {
	idx Int
	func MirFunc
}

fn optimize_func_in_place(var f MirFunc, enums List[MirEnum]) Void {
	forward_fold(f, enums)

	if dead_code_sweep(f) {
		forward_fold(f, enums)
		dead_code_sweep(f)
	}

	if fuse_string_joins(f) { dead_code_sweep(f) }
	grow_strings(f)
	if view_splits(f) { dead_code_sweep(f) }
	range_elide_func(f)
}

fn optimize_batch(batch List[IndexedFunc], enums List[MirEnum]) List[IndexedFunc]! {
	var out = List[IndexedFunc]()

	for item in batch {
		var f = item.func.clone()
		optimize_func_in_place(f, enums)
		out.append(IndexedFunc(item.idx, f))
	}

	return ok(out)
}

// The one rewrite that also runs without the optimizer, so a string built in a loop is
// linear in every build.
export fn grow_module_strings(var mir MirModule) Void {
	for idx in 0..mir.funcs.length() {
		if mir.funcs[idx].is_extern or mir.funcs[idx].blocks.is_empty() { continue }

		grow_strings(mir.funcs[idx])
	}
}

export fn optimize_mir(mir MirModule) MirModule! {
	work_indices := (0..mir.funcs.length()).filter(
		i => not mir.funcs[i].is_extern and not mir.funcs[i].blocks.is_empty()
	)
	var out = List[MirFunc]()

	if work_indices.length() < OPT_MIN_PARALLEL {
		out = mir.funcs.clone()
		for idx in work_indices {
			optimize_func_in_place(out[idx], mir.enums)
		}
	} else {
		for i in 0..mir.funcs.length() {
			if mir.funcs[i].is_extern or mir.funcs[i].blocks.is_empty() {
				out.append(mir.funcs[i].clone())
			} else {
				out.append(mir_func_new("", false, 0, [], 0))
			}
		}

		workers := if work_indices.length() < OPT_MAX_WORKERS {
			work_indices.length()
		} else {
			OPT_MAX_WORKERS
		}
		var tasks = List[Promise[List[IndexedFunc]]]()

		for w in 0..workers {
			var batch = List[IndexedFunc]()
			var k = w

			while k < work_indices.length() {
				fi := work_indices[k]
				batch.append(IndexedFunc(fi, mir.funcs[fi].clone()))
				k += workers
			}

			enums_copy := mir.enums.clone()
			tasks.append(promise(() => optimize_batch(batch, enums_copy)))
		}

		for task in tasks {
			done := task.wait()?

			for item in done {
				idx := item.idx
				out[idx] = item.func
			}
		}
	}

	var mod = MirModule(
		funcs: out,
		structs: mir.structs.clone(),
		uses_runtime: mir.uses_runtime,
		enums: mir.enums.clone(),
		list_elems: mir.list_elems.clone(),
		map_keys: mir.map_keys.clone(),
		map_vals: mir.map_vals.clone(),
		promise_inners: mir.promise_inners.clone(),
		result_oks: mir.result_oks.clone(),
		result_errs: mir.result_errs.clone(),
		error_struct_ty: mir.error_struct_ty,
		native_failure_ty: mir.native_failure_ty,
		described_natives: mir.described_natives.clone(),
		vtable_thunks: mir.vtable_thunks.clone(),
		source_files: mir.source_files.clone(),
		source_line_starts: mir.source_line_starts.clone(),
		parks: mir.parks.clone(),
		boxed_opts: mir.boxed_opts.clone(),
		owns_structs: mir.owns_structs.clone(),
		owns_enums: mir.owns_enums.clone(),
		fn_arg_is_word: mir.fn_arg_is_word.clone(),
		fn_param_counts: mir.fn_param_counts.clone(),
	)
	add_iface_thunks(mod)
	inline_module(mod)
	specialize_int_sorts(mod)
	drop_uninlined_thunks(mod)
	prune_dead_funcs(mod)
	return ok(mod)
}
