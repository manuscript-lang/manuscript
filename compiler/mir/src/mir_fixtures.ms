// MIR built by hand for tests of block parameters, in every package that reads MIR.
import (
	MIR_TY_BOOL,
	MIR_TY_INT,
	MOP_ADD,
	MOP_BLOCK_PARAM,
	MOP_BRIF,
	MOP_CMP_LT,
	MOP_ICONST,
	MOP_JMP,
	MOP_LOCAL_LOAD,
	MOP_RET,
	MirModule,
	mir_func_new
) from "./mir.ms"

// `fn sum_to(n Int) Int`: a loop whose counter and total are block parameters.
//
//   bb0: n = load l0; jmp bb1(0, 0)
//   bb1(i, total): brif i < n, bb2, bb3
//   bb2: jmp bb1(i + 1, total + i)
//   bb3: ret total
export fn sum_loop_module() MirModule {
	var f = mir_func_new("sum_to", true, 1, [MIR_TY_INT], MIR_TY_INT)
	sp := f.spans[0].clone()
	entry := f.new_block()
	head := f.new_block()
	body := f.new_block()
	done := f.new_block()
	n := f.emit(entry, MOP_LOCAL_LOAD, MIR_TY_INT, 0, 0, sp.clone())
	zero := f.emit(entry, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, sp.clone())
	f.terminate(entry, MOP_JMP, head, 0, sp.clone())
	f.set_edge_args(f.blocks[entry.to_int()].term, 0, [zero, zero])

	i := f.emit(head, MOP_BLOCK_PARAM, MIR_TY_INT, 0, 0, sp.clone())
	total := f.emit(head, MOP_BLOCK_PARAM, MIR_TY_INT, 1, 0, sp.clone())
	more := f.emit(head, MOP_CMP_LT, MIR_TY_BOOL, i, n, sp.clone())
	ex := f.push_extra(body)
	void f.push_extra(done)
	f.terminate(head, MOP_BRIF, more, ex, sp.clone())

	one := f.emit(body, MOP_ICONST, MIR_TY_INT, f.add_int(1), 0, sp.clone())
	next := f.emit(body, MOP_ADD, MIR_TY_INT, i, one, sp.clone())
	sum := f.emit(body, MOP_ADD, MIR_TY_INT, total, i, sp.clone())
	f.terminate(body, MOP_JMP, head, 0, sp.clone())
	f.set_edge_args(f.blocks[body.to_int()].term, 0, [next, sum])
	f.terminate(done, MOP_RET, total, 0, sp)
	return MirModule(funcs: [f])
}
