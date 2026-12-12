// Stack-depth check. A function that can recurse (it lies on a call cycle, or calls
// through a closure, interface or method) starts by asking `stack.low` whether the
// stack pointer is within reach of the running segment's limit. If so, it stores its
// parameters in a frame record, runs its shim `<name>.grow` on a new stack segment with
// `task.grow`, and returns what the shim left in the record. The shim is ordinary MIR:
// it loads the parameters, calls the function and stores the result. Backends see only
// the two ops. Runs last, after inlining and pruning.
import (
	display_fn_name from "./display.ms",
	frame_bound from "./frame.ms",
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_ENUM_BASE,
	MIR_TY_FN_BASE,
	MIR_TY_STRUCT_BASE,
	MIR_TY_VOID,
	MOP_BRIF,
	MOP_CALL,
	MOP_CLOSURE,
	MOP_FIELD_GET,
	MOP_FIELD_SET,
	MOP_IFACE_CALL,
	MOP_INDIRECT_CALL,
	MOP_JMP,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_RET,
	MOP_STACK_LOW,
	MOP_STRUCT_INIT,
	MOP_TASK_GROW,
	MirBlock,
	MirFunc,
	MirModule,
	MirStruct,
	mir_func_new from "./mir.ms",
	enum_needs_drop,
	mark_owners,
	owners_marked,
	struct_needs_drop,
	type_is_recursive from "./needs_drop.ms",
	Span, span_none from "@syntax/span.ms",
)

// A function whose frame is above this many bytes is checked even when it cannot
// recurse: the check of the function above it leaves only a small headroom, and a
// callee with a larger frame would step over the guard page.
LARGE_FRAME Int := 8192
// A frame above this many bytes, once allocated, may already sit below the guard page,
// and the grow path could not run in it. The function keeps its place and becomes the
// check; its body moves to `<name>.body`.
STUB_FRAME Int := 16384

// Where the walk over a function's direct calls stopped.
type Cursor {
	block, inst Int
}

fn id32(n Int) UInt32 => n.to_uint32() or 0

fn has_body(f &MirFunc) Bool => not f.is_extern and not f.blocks.is_empty()

// The next function `f` calls directly from `cur` on, or -1 when there is none.
fn next_callee(f &MirFunc, var cur &Cursor) Int {
	while cur.block < f.blocks.length().to_int_wrapping() {
		insts := f.blocks[cur.block].insts

		while cur.inst < insts.length().to_int_wrapping() {
			id := insts[cur.inst].to_int()
			cur.inst += 1
			if f.ops[id] == MOP_CALL { return f.a[id].to_int() }
		}

		cur.block += 1
		cur.inst = 0
	}

	return -1
}

// Whether `f` runs code that can reach any function through a pointer.
fn calls_indirectly(f &MirFunc) Bool {
	for blk in f.blocks {
		for id in blk.insts {
			op := f.ops[id.to_int()]
			if op == MOP_INDIRECT_CALL or op == MOP_IFACE_CALL { return true }
		}
	}

	return false
}

// Strongly connected components over direct calls (Tarjan, without recursion of its
// own: the compiler must not overflow on the call graph it checks). A function in a
// component of two or more, or calling itself, is recursive.
fn recursive_funcs(funcs &List[MirFunc]) List[Bool] {
	n := funcs.length()
	var recursive = [false].repeated(n)
	var index = [0].repeated(n)
	var low = [0].repeated(n)
	var on_stack = [false].repeated(n)
	var stack = List[Int]()
	var counter = 0

	for root in 0..n {
		if index[root] != 0 or not has_body(funcs[root]) { continue }

		var frames = [root]
		var cursors = [Cursor(0, 0)]
		counter += 1
		index[root] = counter
		low[root] = counter
		stack.append(root.to_int_wrapping())
		on_stack[root] = true

		while not frames.is_empty() {
			top := frames.length().to_int_wrapping() - 1
			f := frames[top]
			var cur = cursors[top].clone()
			callee := next_callee(funcs[f], cur)
			cursors[top.to_uint64_wrapping()] = cur

			if callee >= 0 {
				if callee == f.to_int_wrapping() { recursive[f] = true }
				if callee >= n.to_int_wrapping() or not has_body(funcs[callee]) {
					continue
				}

				if index[callee] == 0 {
					counter += 1
					index[callee.to_uint64_wrapping()] = counter
					low[callee.to_uint64_wrapping()] = counter
					stack.append(callee)
					on_stack[callee.to_uint64_wrapping()] = true
					frames.append(callee.to_uint64_wrapping())
					cursors.append(Cursor(0, 0))
				} else if on_stack[callee] and index[callee] < low[f] {
					low[f] = index[callee]
				}

				continue
			}

			frames.pop()
			cursors.pop()

			if not frames.is_empty() {
				parent := frames[frames.length() - 1]
				if low[f] < low[parent] { low[parent] = low[f] }
			}

			if low[f] != index[f] { continue }

			// `f` roots a component: everything above it on the stack is a member.
			var members = List[Int]()

			while true {
				member := stack.pop() or f.to_int_wrapping()
				on_stack[member.to_uint64_wrapping()] = false
				members.append(member)
				if member == f.to_int_wrapping() { break }
			}

			if members.length() > 1 {
				for member in members { recursive[member.to_uint64_wrapping()] = true }
			}
		}
	}

	return recursive
}

// The record the shim of `f` fills: its parameters, then its result. Records with the
// same field types and var flags are shared, so a program makes one per signature, not
// one per function.
fn frame_struct(var mod &MirModule, f &MirFunc, var made &Map[String, UInt32]) UInt32 {
	var key = f"{f.ret_type}"
	var types = List[UInt32]()
	var ptrs = List[Bool]()
	var names = List[String]()

	for p in 0..f.param_count.to_int() {
		is_var := p < f.param_is_var.length().to_int_wrapping() and f.param_is_var[p]
		types.append(f.local_types[p])
		ptrs.append(is_var)
		names.append(f"p{p}")
		key = f"{key},{f.local_types[p]}{if is_var { "v" } else { "" }}"
	}

	if f.ret_type != MIR_TY_VOID {
		types.append(f.ret_type)
		ptrs.append(false)
		names.append("result")
	}

	known := made.get(key)
	if known != null { return known }

	idx := mod.structs.length()
	field_count := types.length()
	ty := MIR_TY_STRUCT_BASE + id32(idx.to_int_wrapping())
	mod.structs.append(MirStruct(
		name: f"__frame{idx}", field_types: types, field_names: names,
		field_default_funcs: [id32(0)].repeated(field_count), field_is_ptr: ptrs
	))
	made[key] = ty
	return ty
}

fn shown_name(f &MirFunc) String {
	if f.display.is_empty() { return display_fn_name(f.name) }
	return f.display.clone()
}

// The function `<name>.grow(frame)`: runs `f` on the parameters in `frame` and stores
// the result.
fn make_shim(f &MirFunc, fid Int, frame UInt32) MirFunc {
	var shim = mir_func_new(f"{f.name}.grow", false, 1, [frame], MIR_TY_VOID)

	// Named by what `f` shows (`main.closure`), not its internal name: a lambda's
	// `__lam_<N>` counts every function before it, so one added function would
	// otherwise change the text of every shim after it.
	shim.display = f"{shown_name(f)}.grow"
	shim.param_is_var = [true]
	shim.span = f.span.clone()

	b := shim.new_block()
	loaded := shim.emit(b, MOP_LOCAL_LOAD, frame, 0, 0, span_none())
	argc := f.param_count.to_int()
	call_ex := shim.push_extra(id32(argc))

	for p in 0..argc {
		field := shim.emit(
			b, MOP_FIELD_GET, f.local_types[p], loaded, id32(p), span_none()
		)
		void shim.push_extra(field)
	}

	result := shim.emit(b, MOP_CALL, f.ret_type, id32(fid), call_ex, span_none())

	if f.ret_type != MIR_TY_VOID {
		set_ex := shim.push_extra(id32(argc))
		void shim.push_extra(result)
		void shim.emit(b, MOP_FIELD_SET, MIR_TY_VOID, 0, set_ex, span_none())
	}

	shim.terminate(b, MOP_RET, MIR_NONE, 0, span_none())
	return shim
}

// Makes room for a new entry block: every block moves up one place, so the old entry is
// block 1 and every jump to a block still reaches the same code. Backends emit blocks
// in order, so the old entry must stay ahead of the blocks it leads to.
fn shift_blocks(var f &MirFunc) Void {
	var shifted = [MirBlock([], MIR_NONE)]

	for blk in f.blocks {
		shifted.append(blk.clone())
		if blk.term == MIR_NONE { continue }

		t := blk.term.to_int()

		if f.ops[t] == MOP_JMP {
			t_at := t.to_uint64_wrapping()
			f.a[t_at] += 1
		}

		if f.ops[t] == MOP_BRIF {
			ex := f.b[t].to_int()
			ex_at := ex.to_uint64_wrapping()
			f.extra[ex_at] += 1
			f.extra[(ex + 1).to_uint64_wrapping()] = f.extra[ex + 1] + 1
		}
	}

	f.blocks = shifted
}

fn first_body_span(f &MirFunc) Span {
	for blk in f.blocks {
		for id in blk.insts {
			idx := id.to_int()

			if idx < f.spans.length().to_int_wrapping() {
				sp := f.spans[idx]
				if sp.start != 0 or sp.end != 0 {
					return sp.clone()
				}
			}
		}
	}

	return f.span.clone()
}

// Puts the check first in `f`: the new block 0 asks `stack.low` and either runs the old
// entry, now block 1, or the cold grow path, which runs `shim` on a new segment.
fn add_check(var f &MirFunc, shim_id, frame, headroom UInt32, body_span Span) Void {
	argc := f.param_count.to_int()
	shift_blocks(f)

	grow := f.new_block()
	cont := id32(1)
	low := f.emit(0, MOP_STACK_LOW, MIR_TY_BOOL, headroom, 0, span_none())
	branch_ex := f.push_extra(grow)
	void f.push_extra(cont)
	f.terminate(0, MOP_BRIF, low, branch_ex, span_none())

	// The grow path.
	slot := f.add_local(frame)
	var vals = List[UInt32]()

	for p in 0..argc {
		is_var := p < f.param_is_var.length().to_int_wrapping() and f.param_is_var[p]
		op := if is_var { MOP_LOCAL_ADDR } else { MOP_LOCAL_LOAD }
		vals.append(f.emit(grow, op, f.local_types[p], id32(p), 0, span_none()))
	}

	// With no parameters there is nothing to store: the shim only writes the result.
	if argc > 0 {
		init_ex := f.push_extra(id32(argc))
		for v in vals { void f.push_extra(v) }

		record := f.emit(
			grow, MOP_STRUCT_INIT, frame, frame - MIR_TY_STRUCT_BASE, init_ex,
			span_none()
		)
		void f.emit(grow, MOP_LOCAL_STORE, MIR_TY_VOID, slot, record, span_none())
	}

	addr := f.emit(grow, MOP_LOCAL_ADDR, frame, slot, 0, span_none())
	closure := f.emit(grow, MOP_CLOSURE, MIR_TY_FN_BASE, shim_id, addr, span_none())
	void f.emit(grow, MOP_TASK_GROW, MIR_TY_VOID, closure, 0, body_span)

	if f.ret_type == MIR_TY_VOID {
		f.terminate(grow, MOP_RET, MIR_NONE, 0, span_none())
	} else {
		done := f.emit(grow, MOP_LOCAL_LOAD, frame, slot, 0, span_none())
		out := f.emit(grow, MOP_FIELD_GET, f.ret_type, done, id32(argc), span_none())
		f.terminate(grow, MOP_RET, out, 0, span_none())
	}

	f.blocks[grow.to_int()].cold = true
}

// `f` becomes the check and the grow path; its code is the new function `<name>.body`, which
// the check calls when the stack has room. Returns the stub.
fn split_body(var mod &MirModule, f &MirFunc) MirFunc {
	var body = f.clone()
	body.name = f"{f.name}.body"
	body.exported = false

	body_id := id32(mod.funcs.length().to_int_wrapping())
	mod.funcs.append(body)

	var stub = mir_func_new(
		f.name.clone(), f.exported, f.param_count,
		(0..f.param_count.to_int()).map(p => f.local_types[p]), f.ret_type
	)
	stub.param_is_var = f.param_is_var.clone()
	stub.recv_move = f.recv_move
	stub.tail_callee = body_id.to_int()
	stub.span = f.span.clone()

	b := stub.new_block()
	argc := f.param_count.to_int()
	call_ex := stub.push_extra(id32(argc))

	for p in 0..argc {
		is_var := p < f.param_is_var.length().to_int_wrapping() and f.param_is_var[p]
		op := if is_var { MOP_LOCAL_ADDR } else { MOP_LOCAL_LOAD }
		arg := stub.emit(b, op, f.local_types[p], id32(p), 0, span_none())
		void stub.push_extra(arg)
	}

	result := stub.emit(b, MOP_CALL, f.ret_type, body_id, call_ex, span_none())
	stub.terminate(
		b, MOP_RET, if f.ret_type == MIR_TY_VOID { MIR_NONE } else { result }, 0,
		span_none()
	)
	return stub
}

// Adds the stack check to every function that can recurse, and to every function with a
// large frame. Returns whether any function changed.
export fn insert_stack_checks(var mod &MirModule) Bool {
	recursive := recursive_funcs(mod.funcs)
	var made = Map[String, UInt32]()
	count := mod.funcs.length()
	var changed = false

	for fi in 0..count {
		f := mod.funcs[fi].clone()
		if not has_body(f) { continue }

		bound := frame_bound(mod, f)
		if not (recursive[fi] or calls_indirectly(f) or bound > LARGE_FRAME) {
			continue
		}

		frame := frame_struct(mod, f, made)
		body_sp := if bound > STUB_FRAME { span_none() } else { first_body_span(f) }
		var target_fi = fi

		if bound > STUB_FRAME {
			stub := split_body(mod, f)
			target_fi = stub.tail_callee.to_uint64_wrapping()
			mod.funcs[fi] = stub
		}

		shim_id := id32(mod.funcs.length().to_int_wrapping())
		mod.funcs.append(make_shim(f, target_fi.to_int_wrapping(), frame))
		add_check(mod.funcs[fi], shim_id, frame, id32(bound), body_sp)
		changed = true
	}

	if not owners_marked(mod) { mark_owners(mod) }

	if not mod.uses_runtime and not changed {
		for si in 0..mod.structs.length().to_int_wrapping() {
			if (
				struct_needs_drop(mod, si)
				and type_is_recursive(mod, MIR_TY_STRUCT_BASE + id32(si))
			) {
				mod.uses_runtime = true
				break
			}
		}

		if not mod.uses_runtime {
			for ei in 0..mod.enums.length().to_int_wrapping() {
				if (
					enum_needs_drop(mod, ei)
					and type_is_recursive(mod, MIR_TY_ENUM_BASE + id32(ei))
				) {
					mod.uses_runtime = true
					break
				}
			}
		}
	}

	if changed { mod.uses_runtime = true }
	return changed
}
