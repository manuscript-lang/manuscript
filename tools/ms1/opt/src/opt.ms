// Batched parallel two-pass MIR optimizer (forward fold + backward CFG/DCE
// sweep + bottom-up direct call inlining + safe dead-function body pruning).
import (
	Promise, promise from "@std/concurrency/promise.ms",

	dead_code_sweep from "./dce.ms",
	forward_fold from "./forward.ms",
	fuse_lists from "./fuse.ms",
	inline_module, prune_dead_funcs from "./inline.ms",
	range_elide_func from "./range.ms",
	specialize_int_sorts from "./sort_order.ms",
	view_splits from "./splitview.ms",
	promote_module_locals from "./ssa.ms",
	grow_strings from "./strgrow.ms",
	fuse_string_joins from "./strjoin.ms",
	add_iface_thunks, drop_uninlined_thunks from "./thunks.ms",
	Unwind, unwind_facts from "./unwind.ms",
	MirEnum, MirFunc, MirModule, mir_func_new from "@mir/mir.ms",
)

OPT_MIN_PARALLEL Int := 16
OPT_MAX_WORKERS Int := 8

type IndexedFunc {
	idx Int
	func MirFunc
}

fn optimize_func_in_place(var f &MirFunc, enums &List[MirEnum], uw &Unwind) Void {
	forward_fold(f, enums)

	if dead_code_sweep(f) {
		forward_fold(f, enums)
		dead_code_sweep(f)
	}

	if fuse_string_joins(f) { dead_code_sweep(f) }
	grow_strings(f)
	if view_splits(f) { dead_code_sweep(f) }
	range_elide_func(f, uw)
}

fn optimize_batch(
	batch &List[IndexedFunc], enums &List[MirEnum], uw &Unwind
) List[IndexedFunc]! {
	var out = List[IndexedFunc](reserve: batch.length())

	for item in batch {
		var f = item.func.clone()
		optimize_func_in_place(f, enums, uw)
		out.append(IndexedFunc(item.idx, f))
	}

	return ok(out)
}

// The one rewrite that also runs without the optimizer, so a string built in a loop is
// linear in every build.
export fn grow_module_strings(var mir &MirModule) Void {
	for idx in 0..mir.funcs.length().to_int_wrapping() {
		if mir.funcs[idx].is_extern or mir.funcs[idx].blocks.is_empty() { continue }

		grow_strings(mir.funcs[idx])
	}
}

// Optimizes `mir` in place with up to `max_workers` parallel threads, avoiding
// redundant module/function clones and pruning unreachable functions before running
// per-function passes and inlining. If a worker fails and an error is returned, `mir`
// is left in an indeterminate state and must be discarded by the caller.
export fn optimize_mir_in_place(
	var mir &MirModule, max_workers Int = OPT_MAX_WORKERS
) Void! {
	prune_dead_funcs(mir)

	uw := unwind_facts(mir)
	work_indices := (0..mir.funcs.length().to_int_wrapping()).filter(
		i => not mir.funcs[i].is_extern and not mir.funcs[i].blocks.is_empty()
	)
	var workers = max_workers
	if workers < 1 { workers = 1 }
	if workers > OPT_MAX_WORKERS { workers = OPT_MAX_WORKERS }
	if workers > work_indices.length().to_int_wrapping() {
		workers = work_indices.length().to_int_wrapping()
	}

	if workers <= 1 or work_indices.length().to_int_wrapping() < OPT_MIN_PARALLEL {
		for idx in work_indices {
			optimize_func_in_place(mir.funcs[idx], mir.enums, uw)
		}
	} else {
		var tasks = List[Promise[List[IndexedFunc]]]()

		// Spawn `workers - 1` background batches (moving functions out of `mir.funcs`
		// so worker threads clone and optimize in parallel) and run batch 0 in place
		// on the calling thread with zero clones.
		for w in 1..workers {
			var batch = List[IndexedFunc]()
			var k = w

			while k < work_indices.length().to_int_wrapping() {
				fi := work_indices[k]
				moved := mir.funcs.replace(
					fi.to_uint64_wrapping(), mir_func_new("", false, 0, [], 0)
				)
				batch.append(IndexedFunc(fi, moved))
				k += workers
			}

			if batch.is_empty() { continue }

			enums_copy := mir.enums.clone()
			uw_copy := Unwind(uw.parks.clone(), uw.quiet.clone())
			tasks.append(promise(() => optimize_batch(batch, enums_copy, uw_copy)))
		}

		var local_k = 0

		while local_k < work_indices.length().to_int_wrapping() {
			fi := work_indices[local_k]
			optimize_func_in_place(mir.funcs[fi], mir.enums, uw)
			local_k += workers
		}

		for task in tasks {
			done := task.wait()?

			for item in done {
				idx := item.idx
				mir.funcs[idx.to_uint64_wrapping()] = item.func
			}
		}
	}

	add_iface_thunks(mir)
	inline_module(mir)
	specialize_int_sorts(mir)
	drop_uninlined_thunks(mir)
	prune_dead_funcs(mir)

	// The passes above read locals as memory; from here the scalar locals are values,
	// and forwarding, list fusion and dead-code removal work on them. A pass moves
	// above this line once it reads values.
	promote_module_locals(mir)

	for idx in 0..mir.funcs.length().to_int_wrapping() {
		if mir.funcs[idx].is_extern or mir.funcs[idx].blocks.is_empty() { continue }

		forward_fold(mir.funcs[idx], mir.enums)
		dead_code_sweep(mir.funcs[idx])
		void fuse_lists(mir.funcs[idx], mir.enums)
	}
}

export fn optimize_mir(mir &MirModule) MirModule! {
	var copy = mir.clone()
	optimize_mir_in_place(copy)?
	return ok(copy)
}
