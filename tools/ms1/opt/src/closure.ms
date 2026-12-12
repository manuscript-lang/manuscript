// A call through a closure that the same function built, and never rebinds, goes to the
// closure's body directly. The inliner then treats it as any call, and the closure that
// nothing calls any more is dead code.
import (
	collect_addr_taken from "./forward.ms",
	MIR_NONE,
	MIR_TY_INT,
	MIR_TY_VOID,
	MOP_CALL,
	MOP_CLOSURE,
	MOP_CLOSURE_BORROW,
	MOP_DROP,
	MOP_FIELD_ADDR,
	MOP_ICONST,
	MOP_INDIRECT_CALL,
	MOP_LIST_ELEM_ADDR,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MAP_ELEM_ADDR,
	MirFunc,
	MirModule,
	mir_scope_of from "@mir/mir.ms",
	operands_of from "@mir/operands.ms",
)

// The `closure` instruction behind `value`: `value` itself, or the one a borrow marker
// wraps (a closure that borrows its captures is marked, and the marker changes who
// frees the environment, not what a call runs), else MIR_NONE.
fn closure_behind(f &MirFunc, value UInt32) UInt32 {
	if value == MIR_NONE { return MIR_NONE }

	vi := value.to_int()
	if f.ops[vi] == MOP_CLOSURE { return value }
	if f.ops[vi] == MOP_CLOSURE_BORROW and f.ops[f.a[vi].to_int()] == MOP_CLOSURE {
		return f.a[vi]
	}

	return MIR_NONE
}

// For each local, the closure its only store binds, or MIR_NONE. A local that is a
// parameter, has its address taken, or is stored twice binds no known closure. The
// language gives every other local one initialising store that reaches each load, so
// the load always sees that closure.
fn bound_closures(f &MirFunc) List[UInt32] {
	locals := f.local_types.length()
	addr_taken := collect_addr_taken(f)
	var stores = [0].repeated(locals)
	var bound = [MIR_NONE].repeated(locals)

	for blk in f.blocks {
		for id in blk.insts {
			i := id.to_int()
			if f.ops[i] != MOP_LOCAL_STORE { continue }

			loc := f.a[i].to_int()
			if loc >= locals.to_int_wrapping() { continue }

			loc_at := loc.to_uint64_wrapping()
			stores[loc_at] += 1

			closure := closure_behind(f, f.b[i])
			if closure != MIR_NONE { bound[loc.to_uint64_wrapping()] = closure }
		}
	}

	for loc in 0..locals {
		if (
			stores[loc] != 1 or addr_taken[loc]
			or loc.to_int_wrapping() < f.param_count.to_int()
		) {
			bound[loc] = MIR_NONE
		}
	}
	return bound
}

// The `closure` instruction that `callee` always holds, or MIR_NONE.
fn known_closure(f &MirFunc, bound &List[UInt32], callee UInt32) UInt32 {
	if callee == MIR_NONE { return MIR_NONE }

	ci := callee.to_int()
	direct := closure_behind(f, callee)
	if direct != MIR_NONE { return direct }
	if f.ops[ci] != MOP_LOCAL_LOAD { return MIR_NONE }

	loc := f.a[ci].to_int()
	if loc >= bound.length().to_int_wrapping() { return MIR_NONE }

	return bound[loc]
}

// What the closure's body takes: its environment first when it has one, then the call's
// own arguments. Null when the body does not take exactly these, by count and type.
fn direct_args(f &MirFunc, call_id, env UInt32, body &MirFunc) List[UInt32]? {
	ci := call_id.to_int()
	if body.is_extern or body.blocks.is_empty() { return null }
	if f.tys[ci] != body.ret_type { return null }

	ex := f.b[ci].to_int()
	argc := f.extra[ex].to_int()
	var args = List[UInt32]()
	if env != MIR_NONE { args.append(env) }
	for k in 0..argc {
		args.append(f.extra[ex + 1 + k])
	}
	if args.length().to_int_wrapping() != body.param_count.to_int() { return null }
	if args.length() > body.local_types.length() { return null }

	for k in 0..args.length().to_int_wrapping() {
		if f.tys[args[k].to_int()] != body.local_types[k] { return null }
	}
	return args
}

// Puts instruction `op` before position `pos` of block `blk`; its id.
fn emit_before(var f &MirFunc, blk, pos Int, op UInt8, ty, a, b, call UInt32) UInt32 {
	span := f.spans[call.to_int()].clone()
	id := f.emit(blk.to_uint32() or 0, op, ty, a, b, span)
	f.blocks[blk].insts.pop()
	f.blocks[blk].insts.insert(pos.to_uint64_wrapping(), id)
	f.set_scope(id, mir_scope_of(f, call))
	return id
}

// Whether a closure without an environment has a body that still takes one, first and
// by
// address: every lifted body does, a plain integer it never reads. The call passes a
// zero for it.
fn takes_dummy_env(body &MirFunc) Bool {
	return (
		not body.local_types.is_empty() and body.local_types[0] == MIR_TY_INT
		and not body.param_is_var.is_empty() and body.param_is_var[0]
	)
}

// Whether the body's first parameter, its environment, is passed by address.
fn takes_env_by_address(body &MirFunc) Bool {
	return not body.param_is_var.is_empty() and body.param_is_var[0]
}

// Whether `op` makes an address: an environment that is one (a bound method's receiver)
// is the very place the body works on, so a call passes it as it is.
fn makes_address(op UInt8) Bool {
	return (
		op == MOP_LOCAL_ADDR or op == MOP_FIELD_ADDR or op == MOP_LIST_ELEM_ADDR
		or op == MOP_MAP_ELEM_ADDR
	)
}

// Makes the `call` instruction at `pos` of block `blk` a direct call of function
// `target` with `args`. A `var` first parameter takes the environment by address: the
// call gets a local that holds it, and the inlined body then reads that local.
fn call_directly(
	var f &MirFunc, blk, pos, target Int, args &List[UInt32], env_by_address Bool
) Int {
	i := f.blocks[blk].insts[pos].to_int()
	var passed = args.clone()
	var added = 0

	if env_by_address {
		env := args[0]

		if not makes_address(f.ops[env.to_int()]) {
			spill := f.add_local(f.tys[env.to_int()])
			void emit_before(
				f, blk, pos, MOP_LOCAL_STORE, MIR_TY_VOID, spill, env,
				i.to_uint32() or 0
			)
			passed[0] = emit_before(
				f, blk, pos + 1, MOP_LOCAL_ADDR, f.tys[env.to_int()], spill, 0,
				i.to_uint32() or 0
			)
			added = 2
		}
	}

	ex := f.push_extra(passed.length().to_uint32() or 0)
	for arg in passed { void f.push_extra(arg) }
	f.ops[i.to_uint64_wrapping()] = MOP_CALL
	f.a[i.to_uint64_wrapping()] = target.to_uint32() or 0
	f.b[i.to_uint64_wrapping()] = ex
	return added
}

// Turns each `call` through a known closure in function `fi` into a direct call of the
// closure's body; whether any was.
export fn call_known_closures(var module &MirModule, fi Int) Bool {
	bound := bound_closures(module.funcs[fi])
	var changed = false

	for b in 0..module.funcs[fi].blocks.length().to_int_wrapping() {
		var pos = 0

		while pos < module.funcs[fi].blocks[b].insts.length().to_int_wrapping() {
			id := module.funcs[fi].blocks[b].insts[pos]
			i := id.to_int()
			pos += 1
			if module.funcs[fi].ops[i] != MOP_INDIRECT_CALL { continue }

			closure := known_closure(module.funcs[fi], bound, module.funcs[fi].a[i])
			if closure == MIR_NONE { continue }

			target := module.funcs[fi].a[closure.to_int()].to_int()
			if target >= module.funcs.length().to_int_wrapping() { continue }

			var env = module.funcs[fi].b[closure.to_int()]

			if env == MIR_NONE and takes_dummy_env(module.funcs[target]) {
				zero := module.funcs[fi].add_int(0)
				env = emit_before(
					module.funcs[fi], b, pos - 1, MOP_ICONST, MIR_TY_INT, zero, 0, id
				)
				pos += 1
			}

			found := direct_args(module.funcs[fi], id, env, module.funcs[target])
			if found == null { continue }

			pos += call_directly(
				module.funcs[fi], b, pos - 1, target, found,
				takes_env_by_address(module.funcs[target])
			)
			changed = true
		}
	}

	return changed
}

// ---- a closure passed to a function that only calls it ----

SPECIALISE_MAX_SIZE Int := 1500

// The calls inside `body` of the closure parameter `k`, as instruction ids, or null
// when the parameter is used any other way: stored over, addressed, dropped, or read
// for anything but the callee of a call.
fn closure_param_calls(body &MirFunc, k Int) List[UInt32]? {
	if body.is_extern or body.blocks.is_empty() { return null }
	if k < body.param_is_var.length().to_int_wrapping() and body.param_is_var[k] {
		return null
	}

	var uses = [0].repeated(body.ops.length())
	var loads = List[UInt32]()

	for blk in body.blocks {
		for id in blk.insts {
			i := id.to_int()
			op := body.ops[i]
			if op == MOP_LOCAL_LOAD and body.a[i].to_int() == k {
				loads.append(id)
			}
			if (
				(op == MOP_LOCAL_STORE or op == MOP_LOCAL_ADDR or op == MOP_DROP)
				and body.a[i].to_int() == k
			) {
				return null
			}

			for operand in operands_of(body, id) {
				uses[operand.to_int().to_uint64_wrapping()] = uses[operand.to_int()] + 1
			}
		}

		if blk.term != MIR_NONE {
			for operand in operands_of(body, blk.term) {
				uses[operand.to_int().to_uint64_wrapping()] = uses[operand.to_int()] + 1
			}
		}
	}

	var calls = List[UInt32]()

	for blk in body.blocks {
		for id in blk.insts {
			i := id.to_int()
			if body.ops[i] != MOP_INDIRECT_CALL or body.a[i] == MIR_NONE { continue }

			if loads.contains(body.a[i]) and uses[body.a[i].to_int()] == 1 {
				calls.append(id)
			}
		}
	}

	// Every read of the parameter is the callee of one of those calls.
	if calls.length() != loads.length() or calls.is_empty() { return null }

	return calls
}

// Whether a call from `body` with `args` (values of `body`) and result `call_id` may go
// to function `lam` directly. `env_ty` is the closure's environment type, or MIR_NONE
// when it has none.
fn lam_takes(
	body &MirFunc, call_id UInt32, args &List[UInt32], lam &MirFunc, env_ty UInt32
) Bool {
	if lam.is_extern or lam.blocks.is_empty() { return false }
	if body.tys[call_id.to_int()] != lam.ret_type { return false }

	lead := if env_ty == MIR_NONE { 0 } else { 1 }
	if lam.param_count.to_int() != args.length().to_int_wrapping() + lead {
		return false
	}
	if lead == 1 and lam.local_types[0] != env_ty { return false }

	for j in 0..args.length().to_int_wrapping() {
		if body.tys[args[j].to_int()] != lam.local_types[lead + j] { return false }
		if (
			lead + j < lam.param_is_var.length().to_int_wrapping()
			and lam.param_is_var[lead + j]
		) {
			return false
		}
	}

	return true
}

// The arguments of the call instruction `c` of `f`.
fn call_args(f &MirFunc, c Int) List[UInt32] {
	ex := f.b[c].to_int()
	return (0..f.extra[ex].to_int()).map(j => f.extra[ex + 1 + j])
}

// Makes the instruction at `pos` of block `blk` the call of `target` with `args`.
fn set_call(var f &MirFunc, blk, pos, target Int, args &List[UInt32]) Void {
	i := f.blocks[blk].insts[pos].to_int()
	ex := f.push_extra(args.length().to_uint32() or 0)
	for arg in args { void f.push_extra(arg) }
	f.ops[i.to_uint64_wrapping()] = MOP_CALL
	f.a[i.to_uint64_wrapping()] = target.to_uint32() or 0
	f.b[i.to_uint64_wrapping()] = ex
}

// Where the instruction `id` of `f` stands, as block and position.
fn find_inst(f &MirFunc, id UInt32) Cursor {
	for b in 0..f.blocks.length().to_int_wrapping() {
		for p in 0..f.blocks[b].insts.length().to_int_wrapping() {
			if f.blocks[b].insts[p] == id { return Cursor(b, p) }
		}
	}
	return Cursor(0, 0)
}

type Cursor {
	block, inst Int
}

// A copy of `base` whose parameter `k`, a closure, is the environment of closure body
// `lam` (or nothing when it has none), and whose calls of it go to `lam` directly. Null
// when `base` does anything else with the parameter or `lam` does not fit its calls.
fn specialise(
	base &MirFunc, k Int, lam &MirFunc, target Int, env_ty UInt32, name &String
) MirFunc? {
	if count_insts(base) > SPECIALISE_MAX_SIZE { return null }

	found := closure_param_calls(base, k)
	if found == null { return null }

	calls := found
	for c in calls {
		if not lam_takes(base, c, call_args(base, c.to_int()), lam, env_ty) {
			return null
		}
	}

	var copy = base.clone()
	copy.name = name.clone()
	copy.exported = false
	copy.tail_callee = -1

	if env_ty != MIR_NONE {
		while copy.param_is_var.length().to_int_wrapping() < copy.param_count.to_int() {
			copy.param_is_var.append(false)
		}
		copy.local_types[k.to_uint64_wrapping()] = env_ty
		copy.param_is_var[k.to_uint64_wrapping()] = takes_env_by_address(lam)
	}

	for c in calls {
		args := call_args(copy, c.to_int())
		var passed = List[UInt32]()

		if env_ty != MIR_NONE {
			at := find_inst(copy, c)
			env := if takes_env_by_address(lam) {
				emit_before(
					copy, at.block, at.inst, MOP_LOCAL_ADDR, env_ty, k.to_uint32() or 0,
					0, c
				)
			} else {
				emit_before(
					copy, at.block, at.inst, MOP_LOCAL_LOAD, env_ty, k.to_uint32() or 0,
					0, c
				)
			}
			passed.append(env)
		}

		passed.extend(args)

		at := find_inst(copy, c)
		set_call(copy, at.block, at.inst, target, passed)
	}

	return copy
}

fn count_insts(
	f &MirFunc
) Int => f.blocks.map(b => b.insts.length()).sum().to_int_wrapping()

// Gives each call that passes a known closure to a function that only calls it a
// private copy of that function, which calls the closure's body directly and so inlines
// it.
export fn specialise_closure_args(var module &MirModule) Void {
	var made = Map[String, Int]()
	var fi = 0

	while fi < module.funcs.length().to_int_wrapping() {
		if module.funcs[fi].is_extern or module.funcs[fi].blocks.is_empty() {
			fi += 1
			continue
		}

		bound := bound_closures(module.funcs[fi])

		for b in 0..module.funcs[fi].blocks.length().to_int_wrapping() {
			var pos = 0

			while pos < module.funcs[fi].blocks[b].insts.length().to_int_wrapping() {
				id := module.funcs[fi].blocks[b].insts[pos]
				i := id.to_int()

				if module.funcs[fi].ops[i] != MOP_CALL {
					pos += 1
					continue
				}

				step := specialise_call(module, fi, b, pos, bound, made)
				pos += step
			}
		}

		fi += 1
	}
}

// Specialises the call at `pos` of block `b` of function `fi` for its first known
// closure argument; how many positions to move on.
fn specialise_call(
	var module &MirModule, fi, b, start Int, bound &List[UInt32],
	var made &Map[String, Int]
) Int {
	var pos = start
	id := module.funcs[fi].blocks[b].insts[pos]
	i := id.to_int()
	callee := module.funcs[fi].a[i].to_int()
	if callee >= module.funcs.length().to_int_wrapping() or callee == fi { return 1 }

	args := call_args(module.funcs[fi], i)

	for k in 0..args.length().to_int_wrapping() {
		closure := known_closure(module.funcs[fi], bound, args[k])
		if closure == MIR_NONE { continue }

		target := module.funcs[fi].a[closure.to_int()].to_int()
		if target >= module.funcs.length().to_int_wrapping() { continue }

		var env = module.funcs[fi].b[closure.to_int()]

		if env == MIR_NONE and takes_dummy_env(module.funcs[target]) {
			zero := module.funcs[fi].add_int(0)
			env = emit_before(
				module.funcs[fi], b, pos, MOP_ICONST, MIR_TY_INT, zero, 0, id
			)
			pos += 1
		}

		env_ty := if env == MIR_NONE {
			MIR_NONE
		} else {
			module.funcs[fi].tys[env.to_int()]
		}
		key := f"{callee}:{k}:{target}:{env_ty}"

		if not made.contains(key) {
			name := f"{module.funcs[callee].name}.spec{made.length()}"
			copy := specialise(
				module.funcs[callee], k, module.funcs[target], target, env_ty, name
			)

			if copy == null {
				made.add(key.clone(), -1)
			} else {
				made.add(key.clone(), module.funcs.length().to_int_wrapping())
				module.funcs.append(copy)
			}
		}

		spec := made.get(key) or -1
		if spec < 0 { continue }

		var passed = args.clone()

		if env != MIR_NONE {
			if (
				takes_env_by_address(module.funcs[target])
				and not makes_address(module.funcs[fi].ops[env.to_int()])
			) {
				spill := module.funcs[fi].add_local(env_ty)
				void emit_before(
					module.funcs[fi], b, pos, MOP_LOCAL_STORE, MIR_TY_VOID, spill, env,
					id
				)
				passed[k.to_uint64_wrapping()] = emit_before(
					module.funcs[fi], b, pos + 1, MOP_LOCAL_ADDR, env_ty, spill, 0, id
				)
				set_call(module.funcs[fi], b, pos + 2, spec, passed)
				return pos - start + 3
			}

			passed[k.to_uint64_wrapping()] = env
		}

		set_call(module.funcs[fi], b, pos, spec, passed)
		return pos - start + 1
	}

	return pos - start + 1
}
