// A call through a closure that the same function built, and never rebinds, goes to the
// closure's body directly. The inliner then treats it as any call, and the closure that
// nothing calls any more is dead code.
import (
	collect_addr_taken from "./forward.ms",
	MIR_NONE,
	MIR_TY_VOID,
	MOP_CALL,
	MOP_CLOSURE,
	MOP_INDIRECT_CALL,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MirFunc,
	MirModule,
	mir_scope_of from "@mir/mir.ms",
)

// For each local, the closure its only store binds, or MIR_NONE. A local that is a
// parameter, has its address taken, or is stored twice binds no known closure. The
// language gives every other local one initialising store that reaches each load, so
// the load always sees that closure.
fn bound_closures(f MirFunc) List[UInt32] {
	locals := f.local_types.length()
	addr_taken := collect_addr_taken(f)
	var stores = [0].repeated(locals)
	var bound = [MIR_NONE].repeated(locals)

	for blk in f.blocks {
		for id in blk.insts {
			i := id.to_int()
			if f.ops[i] != MOP_LOCAL_STORE { continue }

			loc := f.a[i].to_int()
			if loc >= locals { continue }

			stores[loc] += 1

			value := f.b[i]
			if value != MIR_NONE and f.ops[value.to_int()] == MOP_CLOSURE { bound[loc] = value }
		}
	}

	for loc in 0..locals {
		if stores[loc] != 1 or addr_taken[loc] or loc < f.param_count.to_int() {
			bound[loc] = MIR_NONE
		}
	}
	return bound
}

// The `closure` instruction that `callee` always holds, or MIR_NONE.
fn known_closure(f MirFunc, bound List[UInt32], callee UInt32) UInt32 {
	if callee == MIR_NONE { return MIR_NONE }

	ci := callee.to_int()
	if f.ops[ci] == MOP_CLOSURE { return callee }
	if f.ops[ci] != MOP_LOCAL_LOAD { return MIR_NONE }

	loc := f.a[ci].to_int()
	if loc >= bound.length() { return MIR_NONE }

	return bound[loc]
}

// What the closure's body takes: its environment first when it has one, then the call's
// own arguments. Null when the body does not take exactly these, by count and type.
fn direct_args(f MirFunc, call_id, closure UInt32, body MirFunc) List[UInt32]? {
	ci := call_id.to_int()
	if body.is_extern or body.blocks.is_empty() { return null }
	if f.tys[ci] != body.ret_type { return null }

	ex := f.b[ci].to_int()
	argc := f.extra[ex].to_int()
	env := f.b[closure.to_int()]
	var args = List[UInt32]()
	if env != MIR_NONE { args.append(env) }
	for k in 0..argc {
		args.append(f.extra[ex + 1 + k])
	}
	if args.length() != body.param_count.to_int() { return null }
	if args.length() > body.local_types.length() { return null }

	for k in 0..args.length() {
		if f.tys[args[k].to_int()] != body.local_types[k] { return null }
	}
	return args
}

// Puts instruction `op` before position `pos` of block `blk`; its id.
fn emit_before(var f MirFunc, blk, pos Int, op UInt8, ty, a, b, call UInt32) UInt32 {
	span := f.spans[call.to_int()].clone()
	id := f.emit(blk.to_uint32() or 0, op, ty, a, b, span)
	f.blocks[blk].insts.pop()
	f.blocks[blk].insts.insert(pos, id)
	f.set_scope(id, mir_scope_of(f, call))
	return id
}

// Whether the body's first parameter, its environment, is passed by address.
fn takes_env_by_address(body MirFunc) Bool {
	return not body.param_is_var.is_empty() and body.param_is_var[0]
}

// Makes the `call` instruction at `pos` of block `blk` a direct call of function
// `target` with `args`. A `var` first parameter takes the environment by address: the
// call gets a local that holds it, and the inlined body then reads that local.
fn call_directly(
	var f MirFunc,
	blk,
	pos,
	target Int,
	args List[UInt32],
	env_by_address Bool,
) Int {
	i := f.blocks[blk].insts[pos].to_int()
	var passed = args.clone()
	var added = 0

	if env_by_address {
		env := args[0]
		spill := f.add_local(f.tys[env.to_int()])
		_s := emit_before(
			f,
			blk,
			pos,
			MOP_LOCAL_STORE,
			MIR_TY_VOID,
			spill,
			env,
			i.to_uint32() or 0,
		)
		passed[0] = emit_before(
			f,
			blk,
			pos + 1,
			MOP_LOCAL_ADDR,
			f.tys[env.to_int()],
			spill,
			0,
			i.to_uint32() or 0,
		)
		added = 2
	}

	ex := f.push_extra(passed.length().to_uint32() or 0)
	for arg in passed { _p := f.push_extra(arg) }
	f.ops[i] = MOP_CALL
	f.a[i] = target.to_uint32() or 0
	f.b[i] = ex
	return added
}

// Turns each `call` through a known closure in function `fi` into a direct call of the
// closure's body; whether any was.
export fn call_known_closures(var module MirModule, fi Int) Bool {
	bound := bound_closures(module.funcs[fi])
	var changed = false

	for b in 0..module.funcs[fi].blocks.length() {
		var pos = 0

		while pos < module.funcs[fi].blocks[b].insts.length() {
			id := module.funcs[fi].blocks[b].insts[pos]
			i := id.to_int()
			pos += 1
			if module.funcs[fi].ops[i] != MOP_INDIRECT_CALL { continue }

			closure := known_closure(module.funcs[fi], bound, module.funcs[fi].a[i])
			if closure == MIR_NONE { continue }

			target := module.funcs[fi].a[closure.to_int()].to_int()
			if target >= module.funcs.length() { continue }

			found := direct_args(module.funcs[fi], id, closure, module.funcs[target])
			if found == null { continue }

			pos += call_directly(
				module.funcs[fi],
				b,
				pos - 1,
				target,
				found,
				takes_env_by_address(module.funcs[target]),
			)
			changed = true
		}
	}

	return changed
}
