// Splits a record local into one local per field, so that `promote_locals` can make
// each field a value. A record qualifies when it owns nothing, so a copy equals a move,
// and when every use of its local is a whole load, a whole store, or a field read or
// write through the local's address. Any other use leaves the local a slot.
import (
	substitute_operands from "./ops.ms",
	MIR_NONE,
	MIR_TY_ENUM_BASE,
	MIR_TY_STRUCT_BASE,
	MOP_DROP,
	MOP_FIELD_ADDR,
	MOP_FIELD_GET,
	MOP_FIELD_SET,
	MOP_LIST_APPEND,
	MOP_LIST_CLEAR,
	MOP_LIST_EXTEND,
	MOP_LIST_POP,
	MOP_LIST_SET,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MAP_CLEAR,
	MOP_MAP_SET,
	MOP_PTR_LOAD,
	MOP_PTR_STORE,
	MOP_STRUCT_INIT,
	MirFunc,
	MirModule,
	is_register_ty from "@mir/mir.ms",
	mark_owners, type_needs_drop from "@mir/needs_drop.ms",
	operands_of from "@mir/operands.ms",
)

// Whether a record of type `ty` can be split: it owns nothing and each field is one
// register value held by value.
fn splittable_type(m &MirModule, ty UInt32) Bool {
	if ty < MIR_TY_STRUCT_BASE or ty >= MIR_TY_ENUM_BASE { return false }

	si := (ty - MIR_TY_STRUCT_BASE).to_int()
	if si >= m.structs.length().to_int_wrapping() { return false }

	st := m.structs[si]
	if st.field_types.is_empty() { return false }
	if (st.is_iface or st.is_word or st.is_foreign or st.c_struct or st.close_fn != "") {
		return false
	}

	for k in 0..st.field_types.length().to_int_wrapping() {
		if not is_register_ty(st.field_types[k]) { return false }
		if k < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[k] {
			return false
		}
		if k < st.field_looks.length().to_int_wrapping() and st.field_looks[k] {
			return false
		}
	}

	return not type_needs_drop(m, ty)
}

// Whether `op` names a local in its first operand in a way the split cannot follow.
fn is_other_local_op(op UInt8) Bool {
	return (
		op == MOP_FIELD_SET or op == MOP_DROP or op == MOP_LIST_APPEND
		or op == MOP_LIST_SET or op == MOP_LIST_CLEAR or op == MOP_LIST_POP
		or op == MOP_LIST_EXTEND or op == MOP_MAP_SET or op == MOP_MAP_CLEAR
	)
}

// The locals that split, and for each local address and field address the local and
// field it stands for (-1 for any other instruction).
type Plan {
	ok List[Bool]
	addr_of List[Int]
	field_of List[Int]
}

fn field_count(m &MirModule, ty UInt32) Int {
	return (
		m
		.structs[(ty - MIR_TY_STRUCT_BASE).to_int()]
		.field_types
		.length()
		.to_int_wrapping()
	)
}

fn field_type(m &MirModule, ty UInt32, k Int) UInt32 {
	return m.structs[(ty - MIR_TY_STRUCT_BASE).to_int()].field_types[k]
}

fn find_candidates(f &MirFunc, m &MirModule) List[Bool] {
	n := f.local_types.length()
	var cache = Map[UInt32, Bool]()
	return (0..n).map(
		l => (
			l.to_int_wrapping() >= f.param_count.to_int()
			and not (l < f.param_is_var.length() and f.param_is_var[l])
			and not (l < f.local_is_ptr.length() and f.local_is_ptr[l])
			and splittable_cached(m, f.local_types[l], cache)
		)
	)
}

fn splittable_cached(m &MirModule, ty UInt32, var cache &Map[UInt32, Bool]) Bool {
	known := cache.get(ty)
	if known != null { return known }

	answer := splittable_type(m, ty)
	cache[ty] = answer
	return answer
}

// Finds the locals whose every use has an allowed shape.
fn analyze(f &MirFunc, m &MirModule) Plan {
	n := f.local_types.length()
	ni := f.ops.length()
	var ok = find_candidates(f, m)
	var addr_of = [-1].repeated(ni)
	var field_of = [-1].repeated(ni)

	// The locals' own instructions, and where each address is taken.
	for blk in f.blocks {
		for id in blk.insts {
			i := id.to_int()
			op := f.ops[i]
			a := f.a[i].to_int()

			if op == MOP_LOCAL_STORE and a < n.to_int_wrapping() and ok[a] {
				if f.b[i] == MIR_NONE or f.tys[f.b[i].to_int()] != f.local_types[a] {
					ok[a.to_uint64_wrapping()] = false
				}
			} else if op == MOP_LOCAL_LOAD and a < n.to_int_wrapping() and ok[a] {
				if f.tys[i] != f.local_types[a] { ok[a.to_uint64_wrapping()] = false }
			} else if op == MOP_LOCAL_ADDR and a < n.to_int_wrapping() and ok[a] {
				addr_of[i.to_uint64_wrapping()] = a
			} else if is_other_local_op(op) {
				if a < n.to_int_wrapping() { ok[a.to_uint64_wrapping()] = false }
				if (
					op == MOP_DROP and f.b[i] != MIR_NONE
					and f.b[i].to_int() < n.to_int_wrapping()
				) {
					ok[f.b[i].to_int().to_uint64_wrapping()] = false
				}
			}
		}
	}

	// The field addresses of those addresses.
	for blk in f.blocks {
		for id in blk.insts {
			i := id.to_int()
			if f.ops[i] != MOP_FIELD_ADDR or addr_of[f.a[i].to_int()] < 0 { continue }

			l := addr_of[f.a[i].to_int()]
			k := f.b[i].to_int()

			if k >= field_count(m, f.local_types[l]) {
				ok[l.to_uint64_wrapping()] = false
			} else if f.tys[i] != field_type(m, f.local_types[l], k) {
				ok[l.to_uint64_wrapping()] = false
			} else {
				field_of[i.to_uint64_wrapping()] = k
			}
		}
	}

	// Every use of an address is a field address; every use of a field address is a
	// load or a store through it.
	for blk in f.blocks {
		var insts = blk.insts.clone()
		if blk.term != MIR_NONE { insts.append(blk.term) }

		for id in insts {
			i := id.to_int()
			op := f.ops[i]
			operands := operands_of(f, id)

			for k in 0..operands.length().to_int_wrapping() {
				v := operands[k].to_int()
				if addr_of[v] >= 0 and not (op == MOP_FIELD_ADDR and k == 0) {
					ok[addr_of[v].to_uint64_wrapping()] = false
				}
				if field_of[v] < 0 { continue }

				l := addr_of[f.a[v].to_int()]
				is_load := op == MOP_PTR_LOAD and k == 0
				is_store := op == MOP_PTR_STORE and k == 0
				want := field_type(m, f.local_types[l], field_of[v])
				if is_load and f.tys[i] != want { ok[l.to_uint64_wrapping()] = false }
				if is_store and f.tys[f.b[i].to_int()] != want {
					ok[l.to_uint64_wrapping()] = false
				}
				if not is_load and not is_store { ok[l.to_uint64_wrapping()] = false }
			}
		}
	}

	// An address or field address of a local that stays a slot is no longer tracked.
	for i in 0..ni {
		if addr_of[i] >= 0 and not ok[addr_of[i]] { addr_of[i] = -1 }
		if field_of[i] >= 0 and not ok[addr_of[f.a[i].to_int()]] { field_of[i] = -1 }
	}

	return Plan(ok, addr_of, field_of)
}

// Adds an instruction to `out` without putting it in a block yet.
fn make(var f &MirFunc, var out &List[UInt32], op UInt8, ty, a, b, at UInt32) UInt32 {
	id := f.emit(0, op, ty, a, b, f.spans[at.to_int()].clone())
	void f.blocks[0].insts.pop()
	out.append(id)
	return id
}

// Rewrites the function: field locals for the split locals, and the uses that now read
// and write them.
fn rewrite(var f &MirFunc, m &MirModule, plan &Plan) Void {
	n := f.local_types.length()

	// One local per field of each split local.
	var field_local = (0..n).map(_l => List[UInt32]())

	for l in 0..n {
		if not plan.ok[l] { continue }

		ty := f.local_types[l]
		for k in 0..field_count(m, ty) {
			field_local[l].append(f.add_local(field_type(m, ty, k)))
		}
	}

	// A whole load that only field reads use needs no record: each field read takes the
	// field's value at the load. Any other use of it rebuilds the record.
	var other = [0].repeated(f.ops.length())
	var readers = Map[Int, List[UInt32]]()

	for blk in f.blocks {
		var insts = blk.insts.clone()
		if blk.term != MIR_NONE { insts.append(blk.term) }

		for id in insts {
			ops := operands_of(f, id)

			for k in 0..ops.length().to_int_wrapping() {
				v := ops[k].to_int()
				if f.ops[v] != MOP_LOCAL_LOAD or f.a[v].to_int() >= n.to_int_wrapping() {
					continue
				}
				if not plan.ok[f.a[v].to_int()] { continue }

				if f.ops[id.to_int()] == MOP_FIELD_GET and k == 0 {
					var rs = (readers.get(v) or []).clone()
					rs.append(id)
					readers[v] = rs
				} else {
					v_at := v.to_uint64_wrapping()
					other[v_at] += 1
				}
			}
		}
	}

	var subst = f.ops.map(_o => MIR_NONE)
	var dead = Set[Int]()

	for b in 0..f.blocks.length().to_int_wrapping() {
		var out = List[UInt32]()

		for id in f.blocks[b].insts.clone() {
			i := id.to_int()
			op := f.ops[i]
			a := f.a[i].to_int()
			if op == MOP_LOCAL_ADDR and plan.addr_of[i] >= 0 { continue }
			if op == MOP_FIELD_ADDR and plan.field_of[i] >= 0 { continue }

			if op == MOP_PTR_LOAD and plan.field_of[a] >= 0 {
				l := plan.addr_of[f.a[a].to_int()]
				f.ops[i.to_uint64_wrapping()] = MOP_LOCAL_LOAD
				f.a[i.to_uint64_wrapping()] = field_local[l][plan.field_of[a]]
				f.b[i.to_uint64_wrapping()] = 0
				out.append(id)
				continue
			}

			if op == MOP_PTR_STORE and plan.field_of[a] >= 0 {
				l := plan.addr_of[f.a[a].to_int()]
				f.ops[i.to_uint64_wrapping()] = MOP_LOCAL_STORE
				f.a[i.to_uint64_wrapping()] = field_local[l][plan.field_of[a]]
				out.append(id)
				continue
			}

			if op == MOP_LOCAL_STORE and a < n.to_int_wrapping() and plan.ok[a] {
				store_fields(f, out, field_local[a], f.b[i], i.to_uint32() or 0)
				continue
			}

			if op == MOP_LOCAL_LOAD and a < n.to_int_wrapping() and plan.ok[a] {
				if other[i] > 0 {
					load_whole(f, out, field_local[a], i)
					out.append(id)
				} else {
					read_fields(
						f, out, field_local[a],
						(readers.get(id.to_int()) or []).clone(), subst, dead, i
					)
				}

				continue
			}

			out.append(id)
		}

		f.blocks[b].insts = out
	}

	for b in 0..f.blocks.length().to_int_wrapping() {
		f.blocks[b].insts = f.blocks[b].insts.filter(
			id => not dead.contains(id.to_int())
		)
	}
	while subst.length() < f.ops.length() {
		subst.append(MIR_NONE)
	}
	substitute_operands(f, subst)
}

// Replaces the field reads of the whole load `i` by loads of the field locals, made
// where the whole load was so each read sees the value the record had then.
fn read_fields(
	var f &MirFunc, var out &List[UInt32], fields, readers &List[UInt32],
	var subst &List[UInt32], var dead &Set[Int], i Int
) Void {
	var made = Map[UInt32, UInt32]()

	for r in readers {
		field := f.b[r.to_int()]
		var value = made.get(field) or MIR_NONE

		if value == MIR_NONE {
			fl := fields[field.to_int()]
			ty := f.local_types[fl.to_int()]
			value = make(f, out, MOP_LOCAL_LOAD, ty, fl, 0, i.to_uint32() or 0)
			made[field] = value
		}

		subst[r.to_int().to_uint64_wrapping()] = value
		dead.add(r.to_int())
	}
}

// Stores the fields of the record `value` into the field locals.
fn store_fields(
	var f &MirFunc, var out &List[UInt32], fields &List[UInt32], value, at UInt32
) Void {
	vi := value.to_int()
	var parts = List[UInt32]()

	if f.ops[vi] == MOP_STRUCT_INIT {
		ex := f.b[vi].to_int()
		if f.extra[ex].to_int() == fields.length().to_int_wrapping() {
			for k in 0..fields.length().to_int_wrapping() {
				parts.append(f.extra[ex + 1 + k])
			}
		}
	}

	for k in 0..fields.length().to_int_wrapping() {
		v := if parts.is_empty() {
			make(
				f, out, MOP_FIELD_GET, f.local_types[fields[k].to_int()], value,
				k.to_uint32() or 0, at
			)
		} else {
			parts[k]
		}
		void make(f, out, MOP_LOCAL_STORE, 0, fields[k], v, at)
	}
}

// Turns the whole load `i` into a record built from loads of the field locals.
fn load_whole(var f &MirFunc, var out &List[UInt32], fields &List[UInt32], i Int) Void {
	var values = List[UInt32]()

	for fl in fields {
		ty := f.local_types[fl.to_int()]
		values.append(make(f, out, MOP_LOCAL_LOAD, ty, fl, 0, i.to_uint32() or 0))
	}

	ex := f.push_extra(fields.length().to_uint32() or 0)
	for v in values { void f.push_extra(v) }
	f.ops[i.to_uint64_wrapping()] = MOP_STRUCT_INIT
	f.a[i.to_uint64_wrapping()] = f.tys[i] - MIR_TY_STRUCT_BASE
	f.b[i.to_uint64_wrapping()] = ex
}

// Splits the record locals of `f` that qualify.
export fn split_records(var f &MirFunc, m &MirModule) Void {
	if f.blocks.is_empty() or f.is_extern { return }

	plan := analyze(f, m)
	if not plan.ok.contains(true) { return }

	rewrite(f, m, plan)
}

// The record and enum tables of `mir` with the owner answers marked, which
// `split_records` reads while the functions of `mir` change.
export fn record_info(mir &MirModule) MirModule {
	var info = MirModule(
		funcs: [], structs: mir.structs.clone(), enums: mir.enums.clone(),
		result_oks: mir.result_oks.clone(), result_errs: mir.result_errs.clone(),
		error_struct_ty: mir.error_struct_ty, boxed_opts: mir.boxed_opts.clone()
	)
	mark_owners(info)
	return info
}
