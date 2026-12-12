// The pass behind `ms bench --ops`: a call of `msrt_ops_add(n)` at the head of every
// block, `n` being the block's instruction count plus one for its terminator, so the
// runtime counts the operations the program executes. Runs after the optimizer, so the
// count is the same on every platform and backend, and it counts the program's code,
// not the runtime's.
import (
	MIR_NONE,
	MIR_TY_INT,
	MIR_TY_VOID,
	MOP_CALL,
	MOP_ICONST,
	MirModule,
	mir_func_new,
	mir_ty_of from "./mir.ms",
	span_none from "@syntax/span.ms",
)

export fn count_ops(var mod &MirModule) Void {
	add := mod.funcs.length().to_uint32() or 0
	var counter = mir_func_new("msrt_ops_add", false, 1, [MIR_TY_INT], MIR_TY_VOID)
	counter.is_extern = true
	counter.param_is_var = [false]
	mod.funcs.append(counter)
	mod.uses_runtime = true

	// A call that cannot park or fault: the list is by function, and one past its end
	// is taken to.
	if mod.parks.length().to_int_wrapping() == add.to_int() {
		mod.parks.append(false)
	}

	for fi in 0..add.to_int() {
		if mod.funcs[fi].is_extern or mod.funcs[fi].blocks.is_empty() { continue }

		var f = mod.funcs[fi].clone()

		for bi in 0..f.blocks.length().to_int_wrapping() {
			insts := f.blocks[bi].insts.clone()
			at := if insts.is_empty() { f.blocks[bi].term } else { insts[0] }
			where := if at == MIR_NONE { span_none() } else { f.spans[at.to_int()].clone() }
			count := f.add_int((insts.length() + 1).to_int_wrapping())
			made := f.ops.length().to_uint32() or 0
			f.ops.append(MOP_ICONST)
			f.tys.append(mir_ty_of(MIR_TY_INT))
			f.a.append(count)
			f.b.append(0)
			f.spans.append(where.clone())

			call_args := f.push_extra(1)
			void f.push_extra(made)
			f.ops.append(MOP_CALL)
			f.tys.append(mir_ty_of(MIR_TY_VOID))
			f.a.append(add)
			f.b.append(call_args)
			f.spans.append(where)

			var head = [made, made + 1]
			head.extend(insts)
			f.blocks[bi].insts = head
		}

		mod.funcs[fi.to_uint64_wrapping()] = f
	}
}
