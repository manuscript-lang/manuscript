// Parallel two-pass MIR optimizer (forward fold + backward DCE per function).
import (
	Promise, promise from "@std/concurrency/promise.ms",

	dead_code_sweep from "./dce.ms",
	forward_fold from "./forward.ms",
	MirFunc, MirModule from "@mir/mir.ms",
)

fn optimize_func(move func MirFunc) MirFunc! {
	var f = func
	forward_fold(f)
	dead_code_sweep(f)
	return ok(f)
}

export fn optimize_mir(mir MirModule) MirModule! {
	var tasks = List[Promise[MirFunc]]()

	for f in mir.funcs {
		fc := f.clone()
		tasks.append(promise(() => optimize_func(fc.clone())))
	}

	var out = List[MirFunc]()
	for task in tasks {
		out.append(task.wait()?)
	}
	return ok(
		MirModule(
			funcs: out,
			structs: mir.structs.clone(),
			uses_runtime: mir.uses_runtime,
			enums: mir.enums.clone(),
			list_elems: mir.list_elems.clone(),
			map_keys: mir.map_keys.clone(),
			map_vals: mir.map_vals.clone(),
			promise_inners: mir.promise_inners.clone(),
			source_files: mir.source_files.clone(),
			source_line_starts: mir.source_line_starts.clone(),
		)
	)
}
