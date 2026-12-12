// The thunk of an interface method: the function a vtable slot holds. It takes the
// address of the stored value, reads the receiver from it and calls the concrete
// method, so the inliner can fold the method into it
// (design/proposals/self-host-interface-thunks.md).
import (
	MIR_NONE, MIR_TY_ENUM_BASE, MIR_TY_LIST_BASE, MIR_TY_STRUCT_BASE, MIR_TY_VOID,
	MOP_CALL, MOP_IFACE_BOX, MOP_LOCAL_LOAD, MOP_RET, MirBlock, MirFunc, MirModule,
	THUNK_MARK, mir_func_new
) from "@mir/mir.ms"

fn short_name(full &String) String {
	sep := (full.last_index_of("__") or 18446744073709551615).to_int_wrapping()
	if sep >= 0 { return full.slice((sep + 2).to_uint64_wrapping(), full.length()) }

	return full.clone()
}

// The thunk of `method` for the receiver type `cty`, or nothing when the method does
// not fit the slot exactly: a `var` receiver (the inliner never folds those), another
// parameter or result type, or a parameter taken by address.
fn build_thunk(
	module &MirModule, cty UInt32, isid Int, slot &MirFunc, method_id Int
) MirFunc? {
	m := module.funcs[method_id]
	n := m.param_count.to_int()
	if m.is_extern or m.blocks.is_empty() { return null }
	if n != slot.param_count.to_int() or m.ret_type != slot.ret_type { return null }
	if m.local_types.length().to_int_wrapping() < n or m.local_types[0] != cty {
		return null
	}

	for k in 0..n {
		if k < m.param_is_var.length().to_int_wrapping() and m.param_is_var[k] {
			return null
		}
		if k > 0 and m.local_types[k] != slot.local_types[k] { return null }
	}

	ltypes := (0..n).map(k => m.local_types[k])
	var t = mir_func_new(
		f"{m.name}{THUNK_MARK}{isid}", false, n.to_uint32() or 0, ltypes, m.ret_type
	)
	t.param_is_var = (0..n).map(k => k == 0)
	t.span = m.span.clone()

	entry := t.new_block()
	args := (0..n).map(
		k => t.emit(
			entry, MOP_LOCAL_LOAD, m.local_types[k], k.to_uint32() or 0, 0,
			m.span.clone()
		)
	)
	mex := t.push_extra(n.to_uint32() or 0)
	for a in args {
		void t.push_extra(a)
	}

	result := t.emit(
		entry, MOP_CALL, m.ret_type, method_id.to_uint32() or 0, mex, m.span.clone()
	)
	t.terminate(
		entry, MOP_RET, if m.ret_type == MIR_TY_VOID { MIR_NONE } else { result }, 0,
		m.span.clone()
	)
	return t
}

// Builds the thunk of every slot of every vtable the module boxes into, where the
// method fits it, and records it in `module.vtable_thunks`.
export fn add_iface_thunks(var module &MirModule) Void {
	var by_name = Map[String, Int]()

	for fi in 0..module.funcs.length().to_int_wrapping() {
		f := module.funcs[fi]
		if f.is_extern or f.blocks.is_empty() { continue }

		if not by_name.contains(f.name) {
			by_name.add(f.name.clone(), fi)
		}
	}

	var seen = Map[String, Bool]()
	var slots = List[String]()
	var built = List[MirFunc]()
	n := module.funcs.length()

	for fi in 0..n {
		f := module.funcs[fi]
		if f.is_extern or f.blocks.is_empty() { continue }

		for blk in f.blocks {
			for id in blk.insts {
				i := id.to_int()
				if f.ops[i] != MOP_IFACE_BOX { continue }

				cty := f.tys[f.a[i].to_int()]
				isid := f.b[i].to_int()
				key := f"{cty}.{isid}"
				if seen.contains(key) { continue }

				seen.add(key, true)
				if cty < MIR_TY_STRUCT_BASE or cty >= MIR_TY_LIST_BASE { continue }
				if isid >= module.structs.length().to_int_wrapping() { continue }

				// A struct or an enum that implements the interface.
				is_enum := cty >= MIR_TY_ENUM_BASE
				cs_idx := if is_enum {
					(cty - MIR_TY_ENUM_BASE).to_int()
				} else {
					(cty - MIR_TY_STRUCT_BASE).to_int()
				}
				if is_enum and cs_idx >= module.enums.length().to_int_wrapping() {
					continue
				}
				if not is_enum and cs_idx >= module.structs.length().to_int_wrapping() {
					continue
				}

				cs_name := if is_enum {
					module.enums[cs_idx].name
				} else {
					module.structs[cs_idx].name
				}
				methods := module.structs[isid].iface_methods.clone()

				for mi in 0..methods.length().to_int_wrapping() {
					slot_id := methods[mi].to_int()
					if slot_id >= n.to_int_wrapping() { continue }

					target := by_name.get(
						f"{cs_name}__{short_name(module.funcs[slot_id].name)}"
					)
					if target == null { continue }

					made := build_thunk(
						module, cty, isid, module.funcs[slot_id], target
					)
					if made == null { continue }

					slots.append(f"{cty}.{isid}.{mi}")
					built.append(made)
				}
			}
		}
	}

	for k in 0..built.length().to_int_wrapping() {
		module.vtable_thunks.add(
			slots[k].clone(), (n.to_int_wrapping() + k).to_uint32() or 0
		)
	}
	module.funcs.extend(built)
}

// A thunk whose call the inliner did not fold would show as a frame of its own in a
// fault trace, so the slot goes back to the emitter's text thunk and the body is
// dropped.
export fn drop_uninlined_thunks(var module &MirModule) Void {
	var dropped = List[String]()

	for key in module.vtable_thunks.keys() {
		id := module.vtable_thunks.get(key) or 0
		f := module.funcs[id.to_int()]
		var calls = false
		for blk in f.blocks {
			for inst in blk.insts {
				if f.ops[inst.to_int()] == MOP_CALL { calls = true }
			}
		}
		if calls { dropped.append(key.clone()) }
	}

	for key in dropped {
		id := module.vtable_thunks.get(key) or 0
		module.funcs[id.to_int()].blocks = List[MirBlock]()
		module.vtable_thunks.remove(key)
	}
}
