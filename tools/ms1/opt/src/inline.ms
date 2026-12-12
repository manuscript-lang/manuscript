// Bottom-up direct call inlining (Tarjan SCC order) and safe dead-function
// body pruning (preserving module.funcs indices and all indirect/iface roots).
import (
	call_known_closures, specialise_closure_args from "./closure.ms",
	dead_code_sweep from "./dce.ms",
	forward_fold from "./forward.ms",
	clone_inst_into, resolve_subst, rewrite_inst_operands from "./ops.ms",
	range_elide_func from "./range.ms",
	view_splits from "./splitview.ms",
	grow_strings from "./strgrow.ms",
	fuse_string_joins from "./strjoin.ms",
	Unwind, prune_unwind_tests, unwind_facts from "./unwind.ms",
	MIR_NONE,
	MIR_TY_ENUM_BASE,
	MIR_TY_FN_BASE,
	MIR_TY_LIST_BASE,
	MIR_TY_MAP_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_PROMISE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_SET_BASE,
	MIR_TY_STRUCT_BASE,
	MIR_TY_VOID,
	MOP_BOX_COPY_DEEP,
	MOP_BOX_COPY_SHALLOW,
	MOP_BRIF,
	MOP_CALL,
	MOP_CLOSURE,
	MOP_CLOSURE_BORROW,
	MOP_CLOSURE_SLOT_DROP,
	MOP_ENV_CLONE,
	MOP_IFACE_BOX,
	MOP_IFACE_CALL,
	MOP_IFACE_IS,
	MOP_IFACE_SLOT_DROP,
	MOP_IFACE_TO_STRING,
	MOP_JMP,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_RET,
	MOP_UNWINDING,
	MirBlock,
	MirFunc,
	MirModule,
	MirScope,
	edge_args_of,
	is_iface_thunk,
	kill_inst,
	mir_func_new,
	mir_scope_of from "@mir/mir.ms",
	span_none from "@syntax/span.ms",
)

INLINE_BASE_THRESHOLD Int := 60
INLINE_SINGLE_CALLER_THRESHOLD Int := 400
INLINE_GROWTH_FACTOR Int := 4
INLINE_GROWTH_SLACK Int := 200

// The values the edges of the callee's terminator `cterm` pass, under the caller's ids,
// onto the terminator of `dst_blk`.
fn copy_edge_args(
	var caller &MirFunc, dst_blk UInt32, callee &MirFunc, cterm UInt32,
	inst_map &List[UInt32]
) Void {
	term := caller.blocks[dst_blk.to_int()].term

	for edge in 0..2 {
		args := edge_args_of(callee, cterm, edge)
		if args.is_empty() { continue }

		caller.set_edge_args(term, edge, args.map(v => inst_map[v.to_int()]))
	}
}

fn count_live_insts(
	f &MirFunc
) Int => f.blocks.map(b => b.insts.length()).sum().to_int_wrapping()

fn has_var_param(f &MirFunc) Bool {
	for pv in f.param_is_var {
		if pv { return true }
	}
	return false
}

// The caller local a `var` parameter's argument names, or MIR_NONE: an address of a
// local lets the inlined body use that local itself, as the call does through the
// pointer.
fn aliased_local(caller &MirFunc, arg, param_ty UInt32) UInt32 {
	if arg == MIR_NONE or caller.ops[arg.to_int()] != MOP_LOCAL_ADDR { return MIR_NONE }

	loc := caller.a[arg.to_int()]
	if loc.to_int() >= caller.local_types.length().to_int_wrapping() { return MIR_NONE }
	if caller.local_types[loc.to_int()] != param_ty { return MIR_NONE }

	return loc
}

// Whether every `var` parameter of `callee` gets the address of a local of the caller.
fn var_args_alias(caller &MirFunc, call_id UInt32, callee &MirFunc) Bool {
	ex := caller.b[call_id.to_int()].to_int()

	for k in 0..callee.param_is_var.length().to_int_wrapping() {
		if not callee.param_is_var[k] { continue }

		arg := caller.extra[ex + 1 + k]
		if aliased_local(caller, arg, callee.local_types[k]) == MIR_NONE {
			return false
		}
	}

	return true
}

fn method_short_name(full_name &String) String {
	sep := (full_name.last_index_of("__") or 18446744073709551615).to_int_wrapping()
	if sep >= 0 {
		return full_name.slice((sep + 2).to_uint64_wrapping(), full_name.length())
	}

	return full_name.clone()
}

fn build_concrete_method_map(module &MirModule) Map[String, Int] {
	var by_name = Map[String, Int]()

	for fi in 0..module.funcs.length().to_int_wrapping() {
		f := module.funcs[fi]
		if f.is_extern or f.blocks.is_empty() { continue }

		if not by_name.contains(f.name) {
			by_name.add(f.name.clone(), fi)
		}
	}

	return by_name
}

fn collect_iface_box_targets(
	module &MirModule, f &MirFunc, id UInt32, by_name &Map[String, Int],
	var out &List[Int]
) Void {
	i := id.to_int()
	cty := f.tys[f.a[i].to_int()]
	isid := f.b[i].to_int()
	if isid >= module.structs.length().to_int_wrapping() { return }

	iface := module.structs[isid]
	has_struct := (
		cty >= MIR_TY_STRUCT_BASE
		and cty < MIR_TY_ENUM_BASE
		and (
			cty - MIR_TY_STRUCT_BASE
		).to_int() < module.structs.length().to_int_wrapping()
	)
	has_enum := (
		cty >= MIR_TY_ENUM_BASE and cty < MIR_TY_LIST_BASE
		and (cty - MIR_TY_ENUM_BASE).to_int() < module.enums.length().to_int_wrapping()
	)
	cs_name := if has_struct {
		module.structs[(cty - MIR_TY_STRUCT_BASE).to_int()].name.clone()
	} else if has_enum {
		module.enums[(cty - MIR_TY_ENUM_BASE).to_int()].name.clone()
	} else {
		""
	}

	for mi in 0..iface.iface_methods.length().to_int_wrapping() {
		mfi := iface.iface_methods[mi].to_int()
		if mfi >= module.funcs.length().to_int_wrapping() { continue }

		// A slot with a thunk is reached through it; the thunk calls the method.
		thunk := module.vtable_thunks.get(f"{cty}.{isid}.{mi}")

		if thunk != null {
			out.append(thunk.to_int())
			continue
		}

		bi := by_name.get(f"__iface_bi_{cty}_{isid}_{mi}")

		if bi != null {
			out.append(bi)
			continue
		}

		if not has_struct and not has_enum { continue }

		mname := method_short_name(module.funcs[mfi].name)
		target := by_name.get(f"{cs_name}__{mname}")
		if target != null { out.append(target) }
	}
}

type CallGraph {
	edges List[List[Int]]
	call_sites List[Int]
	addr_taken List[Bool]
}

fn build_call_graph(module &MirModule) CallGraph {
	n := module.funcs.length()
	var edges = List[List[Int]]()
	var call_sites = List[Int]()
	var addr_taken = List[Bool]()

	for fi in 0..n {
		edges.append(List[Int]())
		call_sites.append(0)

		f := module.funcs[fi]
		addr_taken.append(f.exported or f.is_extern or f.name == "main")
	}

	for st in module.structs {
		for mf_id in st.iface_methods {
			mfi := mf_id.to_int()
			if mfi < n.to_int_wrapping() { addr_taken[mfi.to_uint64_wrapping()] = true }
		}
	}

	by_name := build_concrete_method_map(module)

	for fi in 0..n {
		f := module.funcs[fi]
		if f.is_extern or f.blocks.is_empty() { continue }

		var seen_edge = Map[Int, Bool]()

		for blk in f.blocks {
			for id in blk.insts {
				i := id.to_int()
				op := f.ops[i]

				if op == MOP_CALL {
					callee := f.a[i].to_int()

					if callee < n.to_int_wrapping() {
						callee_at := callee.to_uint64_wrapping()
						call_sites[callee_at] += 1

						if not seen_edge.contains(callee) {
							seen_edge.add(callee, true)
							edges[fi].append(callee)
						}
					}
				} else if op == MOP_CLOSURE {
					lifted := f.a[i].to_int()

					if lifted < n.to_int_wrapping() {
						addr_taken[lifted.to_uint64_wrapping()] = true

						// The body is a callee once a call through the closure is
						// direct.
						if not seen_edge.contains(lifted) {
							seen_edge.add(lifted, true)
							edges[fi].append(lifted)
						}
					}
				} else if op == MOP_IFACE_CALL {
					ex := f.b[i].to_int()
					mf_id := f.extra[ex + 1].to_int()
					if mf_id < n.to_int_wrapping() {
						addr_taken[mf_id.to_uint64_wrapping()] = true
					}
				} else if op == MOP_IFACE_BOX {
					var targets = List[Int]()
					collect_iface_box_targets(module, f, id, by_name, targets)
					for t in targets {
						if t < n.to_int_wrapping() {
							addr_taken[t.to_uint64_wrapping()] = true
						}
					}
				}
			}
		}
	}

	return CallGraph(edges, call_sites, addr_taken)
}

type SccOrder {
	order List[Int]
	is_cyclic List[Bool]
}

fn compute_tarjan_sccs(edges &List[List[Int]]) SccOrder {
	n := edges.length()
	var idx_arr = List[Int]()
	var low_arr = List[Int]()
	var on_stack = List[Bool]()
	var is_cyclic = List[Bool]()

	for idx in 0..n {
		idx_arr.append(-1)
		low_arr.append(0)
		on_stack.append(false)
		is_cyclic.append(false)
	}

	var order = List[Int]()
	var tstack = List[Int]()
	var frame_node = List[Int]()
	var frame_edge = List[Int]()
	var next_idx = 0

	for start in 0..n {
		if idx_arr[start] >= 0 { continue }

		idx_arr[start] = next_idx
		low_arr[start] = next_idx
		next_idx += 1
		tstack.append(start.to_int_wrapping())
		on_stack[start] = true
		frame_node.append(start.to_int_wrapping())
		frame_edge.append(0)

		while not frame_node.is_empty() {
			top := frame_node.length().to_int_wrapping() - 1
			v := frame_node[top]
			ei := frame_edge[top]

			if ei < edges[v].length().to_int_wrapping() {
				frame_edge[top.to_uint64_wrapping()] = ei + 1

				w := edges[v][ei]

				if idx_arr[w] < 0 {
					idx_arr[w.to_uint64_wrapping()] = next_idx
					low_arr[w.to_uint64_wrapping()] = next_idx
					next_idx += 1
					tstack.append(w)
					on_stack[w.to_uint64_wrapping()] = true
					frame_node.append(w)
					frame_edge.append(0)
				} else if on_stack[w] {
					if idx_arr[w] < low_arr[v] {
						low_arr[v.to_uint64_wrapping()] = idx_arr[w]
					}
				}

				continue
			}

			frame_node.pop()
			frame_edge.pop()

			if not frame_node.is_empty() {
				parent := frame_node[frame_node.length() - 1]
				if low_arr[v] < low_arr[parent] {
					low_arr[parent.to_uint64_wrapping()] = low_arr[v]
				}
			}

			if low_arr[v] == idx_arr[v] {
				var scc = List[Int]()

				while not tstack.is_empty() {
					w := tstack.pop() or 0
					on_stack[w.to_uint64_wrapping()] = false
					scc.append(w)
					if w == v { break }
				}

				if scc.length() > 1 {
					for u in scc {
						is_cyclic[u.to_uint64_wrapping()] = true
					}
				} else if scc.length() == 1 {
					u := scc[0]

					for dst in edges[u] {
						if dst == u {
							is_cyclic[u.to_uint64_wrapping()] = true
							break
						}
					}
				}

				order.extend(scc)
			}
		}
	}

	return SccOrder(order, is_cyclic)
}

// Whether the call `call_id` passes what `callee` takes, by type, and gets back what it
// returns.
fn call_matches(caller &MirFunc, call_id UInt32, callee &MirFunc) Bool {
	ci := call_id.to_int()
	if caller.tys[ci] != callee.ret_type { return false }

	ex := caller.b[ci].to_int()
	argc := caller.extra[ex].to_int()
	if (
		argc != callee.param_count.to_int()
		or argc > callee.local_types.length().to_int_wrapping()
	) {
		return false
	}

	for k in 0..argc {
		arg_id := caller.extra[ex + 1 + k]
		if arg_id == MIR_NONE or caller.tys[arg_id.to_int()] != callee.local_types[k] {
			return false
		}
	}

	return true
}

// A small function that calls only itself, and does so at most twice, is copied into
// those calls once: each copy runs without a call, a frame or a recursion check of its
// own, and a recursion like `fib` makes a third of the calls. The copy is a snapshot
// taken before, so the unrolling happens once however often the pass runs.
UNROLL_MAX_SIZE Int := 40
UNROLL_MAX_CALLS Int := 2

fn self_call_sites(f &MirFunc, fi Int) List[Cursor] {
	var sites = List[Cursor]()

	for b in 0..f.blocks.length().to_int_wrapping() {
		insts := f.blocks[b].insts

		for p in 0..insts.length().to_int_wrapping() {
			id := insts[p].to_int()
			if f.ops[id] == MOP_CALL and f.a[id].to_int() == fi {
				sites.append(Cursor(b, p))
			}
		}
	}

	return sites
}

fn is_unrollable(f &MirFunc, fi Int, unrolled &List[Bool]) Bool {
	if unrolled[fi] or f.is_extern or f.blocks.is_empty() or has_var_param(f) {
		return false
	}

	calls := self_call_sites(f, fi).length()
	return (
		calls > 0 and calls.to_int_wrapping() <= UNROLL_MAX_CALLS
		and count_live_insts(f) <= UNROLL_MAX_SIZE
	)
}

fn apply_inline_subst(var f &MirFunc, subst &List[UInt32]) Void {
	if subst.is_empty() { return }

	for b in 0..f.blocks.length().to_int_wrapping() {
		for k in 0..f.blocks[b].insts.length().to_int_wrapping() {
			rewrite_inst_operands(f, f.blocks[b].insts[k], subst)
		}
		if f.blocks[b].term != MIR_NONE {
			rewrite_inst_operands(f, f.blocks[b].term, subst)
		}
	}
}

// Copies `f` into each of its own calls, last first, so a split moves only what is
// after the sites still to do.
fn unroll_self_calls(var f &MirFunc, fi Int, snapshot &MirFunc) Bool {
	sites := self_call_sites(f, fi)
	var done = false
	var subst = List[UInt32]()
	var k = sites.length()

	while k > 0 {
		k -= 1

		site := sites[k]
		id := f.blocks[site.block].insts[site.inst]
		if not call_matches(f, id, snapshot) { continue }

		inline_call_at(f, site.block, site.inst, snapshot, subst)
		done = true
	}

	apply_inline_subst(f, subst)
	return done
}

type Cursor {
	block, inst Int
}

fn is_call_eligible(
	caller &MirFunc, caller_id Int, call_id UInt32, callee &MirFunc, callee_id,
	callee_insts Int, is_cyclic &List[Bool], call_sites &List[Int],
	addr_taken &List[Bool], cur_caller_insts, orig_caller_insts Int
) Bool {
	if callee_id == caller_id { return false }
	if callee.is_extern or callee.blocks.is_empty() { return false }
	if is_cyclic[callee_id] { return false }
	if not call_matches(caller, call_id, callee) { return false }
	if not var_args_alias(caller, call_id, callee) { return false }

	single := call_sites[callee_id] == 1 and not addr_taken[callee_id]
	if callee_insts > INLINE_BASE_THRESHOLD {
		if not single or callee_insts > INLINE_SINGLE_CALLER_THRESHOLD {
			return false
		}
	}

	max_caller := orig_caller_insts * INLINE_GROWTH_FACTOR + INLINE_GROWTH_SLACK
	return cur_caller_insts + callee_insts <= max_caller
}

fn reserve_inst(var f &MirFunc, blk UInt32) UInt32 {
	id := f.ops.length().to_uint32() or 0
	f.ops.append(0)
	f.tys.append(0)
	f.a.append(0)
	f.b.append(0)
	f.spans.append(span_none())
	f.blocks[blk.to_int()].insts.append(id)
	return id
}

fn inline_call_at(
	var caller &MirFunc, blk_idx, inst_pos Int, callee &MirFunc, var subst &List[UInt32]
) Void {
	call_id := caller.blocks[blk_idx].insts[inst_pos]
	ci := call_id.to_int()
	ex := caller.b[ci].to_int()
	argc := caller.extra[ex].to_int()
	args := (0..argc).map(k => resolve_subst(subst, caller.extra[ex + 1 + k]))
	call_span := caller.spans[ci].clone()

	// Allocate fresh locals for callee locals + optional return local.
	local_base := caller.local_types.length().to_uint32() or 0

	// A local the callee holds by pointer stays one in the caller.
	while caller.local_is_ptr.length().to_int_wrapping() < local_base.to_int() {
		caller.local_is_ptr.append(false)
	}
	for l in 0..callee.local_types.length().to_int_wrapping() {
		caller.local_is_ptr.append(
			l < callee.local_is_ptr.length().to_int_wrapping() and callee.local_is_ptr[
				l
			]
		)
	}
	caller.local_types.extend(callee.local_types)

	has_ret := callee.ret_type != MIR_TY_VOID
	var ret_loc = MIR_NONE
	if has_ret { ret_loc = caller.add_local(callee.ret_type) }

	// The callee's body is a scope of the caller; its own scopes nest under it.
	// A vtable thunk is the frame of its method already, so the method's body is no
	// scope of its own there.
	scopes_before := caller.scopes.length().to_uint32() or 0
	into_thunk := is_iface_thunk(caller.name)
	body_scope := if into_thunk { mir_scope_of(caller, call_id) } else { scopes_before + 1 }
	scope_off := if into_thunk { scopes_before } else { scopes_before + 1 }
	if not into_thunk {
		caller.scopes.append(MirScope(
			if callee.display.is_empty() {
				callee.name.clone()
			} else {
				callee.display.clone()
			},
			callee.span.file,
			mir_scope_of(caller, call_id),
			call_span.clone(),
		))
	}
	for sc in callee.scopes {
		caller.scopes.append(MirScope(
			sc.name.clone(), sc.file,
			if sc.parent == 0 { body_scope } else { scope_off + sc.parent },
			sc.call.clone()
		))
	}

	// Split caller.blocks[blk_idx] at inst_pos in place so head stays untouched.
	tail_insts := (
		(inst_pos + 1)..caller
		.blocks[blk_idx]
		.insts
		.length()
		.to_int_wrapping()
	).map(k => caller.blocks[blk_idx].insts[k])
	orig_term := caller.blocks[blk_idx].term
	while caller.blocks[blk_idx].insts.length().to_int_wrapping() > inst_pos {
		void caller.blocks[blk_idx].insts.pop()
	}
	caller.blocks[blk_idx].term = MIR_NONE
	kill_inst(caller, ci)

	// The call is followed by its unwinding test: a callee exit that leaves with the
	// byte set goes to that test's leave block, as the test would send it.
	var leave_to = MIR_NONE
	if (
		tail_insts.length() == 1 and orig_term != MIR_NONE
		and caller.ops[tail_insts[0].to_int()] == MOP_UNWINDING
		and caller.ops[orig_term.to_int()] == MOP_BRIF
		and caller.a[orig_term.to_int()] == tail_insts[0]
	) {
		leave_to = caller.extra[caller.b[orig_term.to_int()].to_int()]
	}

	// Allocate callee blocks + continuation block.
	blk_base := caller.blocks.length().to_uint32() or 0

	for idx in 0..callee.blocks.length().to_int_wrapping() {
		made_blk := caller.new_block()
		caller.blocks[made_blk.to_int()].cold = callee.blocks[idx].cold
		caller.blocks[made_blk.to_int()].leaves = callee.blocks[idx].leaves
	}

	cont_blk := caller.new_block()

	// A `var` parameter is the caller's local its argument addresses; any other callee
	// local is a fresh one.
	var local_map = (0..callee.local_types.length().to_int_wrapping()).map(
		l => (local_base + (l.to_uint32() or 0))
	)
	var by_alias = [false].repeated(argc.to_uint64_wrapping())

	for k in 0..callee.param_is_var.length().to_int_wrapping() {
		if not callee.param_is_var[k] { continue }

		loc := aliased_local(caller, args[k], callee.local_types[k])
		if loc == MIR_NONE { continue }

		local_map[k.to_uint64_wrapping()] = loc
		by_alias[k.to_uint64_wrapping()] = true
	}

	// Store call arguments into callee parameter locals and jump to callee entry.
	blk_u32 := blk_idx.to_uint32() or 0

	for k in 0..argc {
		if by_alias[k] { continue }

		k_u32 := k.to_uint32() or 0
		caller.emit(
			blk_u32, MOP_LOCAL_STORE, MIR_TY_VOID, local_base + k_u32, args[k],
			call_span.clone()
		)
	}

	caller.terminate(blk_u32, MOP_JMP, blk_base, 0, call_span.clone())

	// Pass 1: reserve instruction IDs for all callee instructions so cross-block
	// operand references resolve regardless of block order.
	var inst_map = callee.ops.map(o => MIR_NONE)

	for cb in 0..callee.blocks.length().to_int_wrapping() {
		dst_blk := blk_base + (cb.to_uint32() or 0)

		for cid in callee.blocks[cb].insts {
			new_id := reserve_inst(caller, dst_blk)
			inst_map[cid.to_int().to_uint64_wrapping()] = new_id

			inner := mir_scope_of(callee, cid)
			caller.set_scope(
				new_id, if inner == 0 { body_scope } else { scope_off + inner }
			)
		}
	}

	// Pass 2: clone callee instructions and terminators into caller.
	for cb in 0..callee.blocks.length().to_int_wrapping() {
		dst_blk := blk_base + (cb.to_uint32() or 0)

		for cid in callee.blocks[cb].insts {
			clone_inst_into(
				caller, inst_map[cid.to_int()], callee, cid, inst_map, local_map
			)

			// An instruction with no source position stands at the call.
			made := inst_map[cid.to_int()].to_int()
			if caller.spans[made].end == 0 {
				caller.spans[made.to_uint64_wrapping()] = call_span.clone()
			}
		}

		cterm := callee.blocks[cb].term
		if cterm == MIR_NONE { continue }

		cti := cterm.to_int()
		top := callee.ops[cti]
		tspan := callee.spans[cti].clone()

		if top == MOP_JMP {
			caller.terminate(dst_blk, MOP_JMP, blk_base + callee.a[cti], 0, tspan)
			copy_edge_args(caller, dst_blk, callee, cterm, inst_map)
		} else if top == MOP_BRIF {
			var cond = MIR_NONE
			if callee.a[cti] != MIR_NONE { cond = inst_map[callee.a[cti].to_int()] }

			cex := callee.b[cti].to_int()
			t1 := blk_base + callee.extra[cex]
			t2 := blk_base + callee.extra[cex + 1]
			nex := caller.push_extra(t1)
			caller.push_extra(t2)
			caller.terminate(dst_blk, MOP_BRIF, cond, nex, tspan)
			copy_edge_args(caller, dst_blk, callee, cterm, inst_map)
		} else if top == MOP_RET {
			var rval = MIR_NONE
			if callee.a[cti] != MIR_NONE { rval = inst_map[callee.a[cti].to_int()] }
			if has_ret and rval != MIR_NONE {
				caller.emit(
					dst_blk, MOP_LOCAL_STORE, MIR_TY_VOID, ret_loc, rval, tspan.clone()
				)
			}

			leaves := callee.blocks[cb].leaves and leave_to != MIR_NONE
			target := if leaves { leave_to } else { cont_blk }
			caller.terminate(dst_blk, MOP_JMP, target, 0, tspan)

			// A leave exit passes what the call's own unwinding edge passes.
			if leaves {
				caller.set_edge_args(
					caller.blocks[dst_blk.to_int()].term, 0,
					edge_args_of(caller, orig_term, 0)
				)
			}
		}
	}

	// Populate continuation block and record call_id -> ret_val for the single
	// post-inline rewrite pass on `caller`.
	var ret_val = MIR_NONE
	if has_ret {
		ret_val = caller.emit(
			cont_blk, MOP_LOCAL_LOAD, callee.ret_type, ret_loc, 0, call_span
		)
	}
	caller.blocks[cont_blk.to_int()].insts.append_all(tail_insts)
	caller.blocks[cont_blk.to_int()].term = orig_term

	if has_ret and ret_val != MIR_NONE {
		while subst.length().to_int_wrapping() <= ci {
			subst.append(MIR_NONE)
		}
		subst[ci.to_uint64_wrapping()] = ret_val
	}
}

// The range facts come first: an access proven in range has no unwinding test, and the
// plain loop shapes list fusion (after promotion) matches need none.
fn range_pipelines(var f &MirFunc, uw &Unwind) Void {
	range_elide_func(f, uw)
	void prune_unwind_tests(f, uw)
}

export fn inline_module(var module &MirModule) Void {
	specialise_closure_args(module)

	cg := build_call_graph(module)
	scc := compute_tarjan_sccs(cg.edges)
	var unrolled = [false].repeated(module.funcs.length())
	var live_insts = module.funcs.map(f => count_live_insts(f))
	uw := unwind_facts(module)

	for fi in scc.order {
		if module.funcs[fi].is_extern or module.funcs[fi].blocks.is_empty() { continue }

		// The snapshot an unroll copies is taken before the function inlines anything,
		// as C
		// does: its calls stay calls, and each copy is the function as written.
		var did_inline = call_known_closures(module, fi)
		if did_inline {
			live_insts[fi.to_uint64_wrapping()] = count_live_insts(module.funcs[fi])
		}

		start_unrollable := is_unrollable(module.funcs[fi], fi, unrolled)
		start_copy := if start_unrollable {
			module.funcs[fi].clone()
		} else {
			mir_func_new("", false, 0, [], 0)
		}
		orig_insts := live_insts[fi]
		var cur_insts = orig_insts
		var caller = module.funcs.replace(
			fi.to_uint64_wrapping(), mir_func_new("", false, 0, [], 0)
		)
		var subst = List[UInt32]()
		var blk_idx = 0

		while blk_idx < caller.blocks.length().to_int_wrapping() {
			// Scan back-to-front so each splice moves only the short tail after the
			// call instead of repeatedly copying all remaining calls in the block.
			var inst_pos = caller.blocks[blk_idx].insts.length()

			while inst_pos > 0 {
				inst_pos -= 1

				id := caller.blocks[blk_idx].insts[inst_pos]
				if caller.ops[id.to_int()] != MOP_CALL { continue }

				callee_id := caller.a[id.to_int()].to_int()
				if (
					callee_id == fi
					or callee_id >= module.funcs.length().to_int_wrapping()
				) {
					continue
				}

				callee_size := live_insts[callee_id]
				if not is_call_eligible(
					caller, fi, id, module.funcs[callee_id], callee_id, callee_size,
					scc.is_cyclic, cg.call_sites, cg.addr_taken, cur_insts, orig_insts
				) {
					continue
				}

				inline_call_at(
					caller, blk_idx, inst_pos.to_int_wrapping(),
					module.funcs[callee_id], subst
				)
				cur_insts += callee_size
				did_inline = true
			}

			blk_idx += 1
		}

		apply_inline_subst(caller, subst)
		module.funcs[fi.to_uint64_wrapping()] = caller

		// A sibling on a cycle inlined into it can leave it small and self-recursive.
		if start_unrollable or is_unrollable(module.funcs[fi], fi, unrolled) {
			snapshot := if start_unrollable { start_copy } else { module.funcs[fi].clone() }
			unrolled[fi.to_uint64_wrapping()] = true
			if unroll_self_calls(module.funcs[fi], fi, snapshot) { did_inline = true }
		}

		// A list pipeline lowered in place brings in no call, so a function that
		// inlined nothing fuses too.
		if not did_inline { range_pipelines(module.funcs[fi], uw) }

		if did_inline {
			void prune_unwind_tests(module.funcs[fi], uw)

			// Two quick passes: pass 1 folds constants + merges spliced entry/exit
			// blocks, pass 2 forwards parameter/return stores across the newly merged
			// blocks.
			forward_fold(module.funcs[fi], module.enums)
			dead_code_sweep(module.funcs[fi])
			forward_fold(module.funcs[fi], module.enums)
			dead_code_sweep(module.funcs[fi])
			range_pipelines(module.funcs[fi], uw)

			// What the callee's code exposes in this function: a join chain, a string
			// that can grow in place, a split that can be a view, a proven range.
			if fuse_string_joins(module.funcs[fi]) { dead_code_sweep(module.funcs[fi]) }
			grow_strings(module.funcs[fi])
			if view_splits(module.funcs[fi]) { dead_code_sweep(module.funcs[fi]) }
			range_elide_func(module.funcs[fi], uw)
			live_insts[fi.to_uint64_wrapping()] = count_live_insts(module.funcs[fi])
		}
	}
}

// Whether `name` is a module-mangled symbol (`m<digits>__...`) from multi-file project
// checking. When an executable has `main`, unreachable module-mangled exports and
// `__`-prefixed compiler glue are pruned unless reached by live functions or types.
fn is_mangled_module_fn(name &String) Bool {
	if not name.starts_with("m") { return false }

	sep := name.index_of("__")
	if sep == null or sep <= 1 { return false }

	digits := name.slice(1, sep).view_bytes()

	for i in 0..digits.length().to_int_wrapping() {
		b := digits.get(i.to_uint64_wrapping()).to_int()
		if b < 48 or b > 57 { return false }
	}

	return true
}

fn mark_live_fn(fi, n Int, var is_live &List[Bool], var queue &List[Int]) Void {
	if fi >= 0 and fi < n and not is_live[fi] {
		is_live[fi.to_uint64_wrapping()] = true
		queue.append(fi)
	}
}

fn mark_live_by_name(
	by_name &Map[String, Int], name &String, n Int, var is_live &List[Bool],
	var queue &List[Int]
) Void {
	found := by_name.get(name)
	if found != null {
		mark_live_fn(found, n, is_live, queue)
	}
}

// Marks `ty` and every type reachable through its fields, variants, or container
// elements as live, enqueueing the shape hooks, defaults, and interface/closure glue
// that belong to live types only.
fn mark_live_type(
	module &MirModule, ty UInt32, by_name &Map[String, Int],
	var seen_types &Set[UInt32], var is_live &List[Bool], var queue &List[Int]
) Void {
	if ty == 0 or seen_types.contains(ty) { return }

	seen_types.add(ty)

	n := module.funcs.length()

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		if si >= module.structs.length().to_int_wrapping() { return }

		st := module.structs[si]
		for df in st.field_default_funcs {
			mark_live_fn(df.to_int() - 1, n.to_int_wrapping(), is_live, queue)
		}
		for hf in [st.text_hook_fn, st.json_hook_fn, st.eq_hook_fn, st.hash_hook_fn] {
			mark_live_fn(hf.to_int() - 1, n.to_int_wrapping(), is_live, queue)
		}
		for mf_id in st.iface_methods {
			mark_live_fn(mf_id.to_int(), n.to_int_wrapping(), is_live, queue)
		}

		if st.is_iface {
			mark_live_by_name(
				by_name, f"__iface_drop_{si}", n.to_int_wrapping(), is_live, queue
			)
			mark_live_by_name(
				by_name, f"__iface_copy_{si}", n.to_int_wrapping(), is_live, queue
			)
		}

		for ft in st.field_types {
			mark_live_type(module, ft, by_name, seen_types, is_live, queue)
		}
		return
	}

	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		if ei >= module.enums.length().to_int_wrapping() { return }

		en := module.enums[ei]
		for hf in [en.text_hook_fn, en.json_hook_fn, en.eq_hook_fn, en.hash_hook_fn] {
			mark_live_fn(hf.to_int() - 1, n.to_int_wrapping(), is_live, queue)
		}
		for ft in en.flat_field_types {
			mark_live_type(module, ft, by_name, seen_types, is_live, queue)
		}
		return
	}

	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		idx := (ty - MIR_TY_LIST_BASE).to_int()
		if idx < module.list_elems.length().to_int_wrapping() {
			mark_live_type(
				module, module.list_elems[idx], by_name, seen_types, is_live, queue
			)
		}
		return
	}

	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_SET_BASE {
		idx := (ty - MIR_TY_MAP_BASE).to_int()
		if idx < module.map_keys.length().to_int_wrapping() {
			mark_live_type(
				module, module.map_keys[idx], by_name, seen_types, is_live, queue
			)
		}
		if idx < module.map_vals.length().to_int_wrapping() {
			mark_live_type(
				module, module.map_vals[idx], by_name, seen_types, is_live, queue
			)
		}
		return
	}

	if ty >= MIR_TY_SET_BASE and ty < MIR_TY_PROMISE_BASE {
		idx := (ty - MIR_TY_SET_BASE).to_int()
		if idx < module.map_keys.length().to_int_wrapping() {
			mark_live_type(
				module, module.map_keys[idx], by_name, seen_types, is_live, queue
			)
		}
		return
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		mark_live_type(
			module, ty - MIR_TY_NULLABLE_BASE, by_name, seen_types, is_live, queue
		)
		return
	}

	if ty >= MIR_TY_RESULT_BASE and ty < MIR_TY_NULLABLE_BASE {
		idx := (ty - MIR_TY_RESULT_BASE).to_int()
		if idx < module.result_oks.length().to_int_wrapping() {
			mark_live_type(
				module, module.result_oks[idx], by_name, seen_types, is_live, queue
			)
		}
		if idx < module.result_errs.length().to_int_wrapping() {
			mark_live_type(
				module, module.result_errs[idx], by_name, seen_types, is_live, queue
			)
		}
		return
	}

	if ty >= MIR_TY_PROMISE_BASE and ty < MIR_TY_FN_BASE {
		idx := (ty - MIR_TY_PROMISE_BASE).to_int()
		if idx < module.promise_inners.length().to_int_wrapping() {
			mark_live_type(
				module, module.promise_inners[idx], by_name, seen_types, is_live, queue
			)
		}
		return
	}

	if ty >= MIR_TY_FN_BASE and ty < MIR_TY_RESULT_BASE {
		mark_live_by_name(
			by_name, "__fn_slot_drop", n.to_int_wrapping(), is_live, queue
		)
		mark_live_by_name(by_name, "__env_free", n.to_int_wrapping(), is_live, queue)
	}
}

export fn prune_dead_funcs(var module &MirModule) Void {
	n := module.funcs.length()
	if n == 0 { return }

	var has_entry = false
	var has_main = false

	for f in module.funcs {
		if f.name == "main" {
			has_main = true
			has_entry = true
			break
		}

		if f.exported {
			has_entry = true
		}
	}

	if not has_entry { return }

	var is_live = module.funcs.map(f => false)
	var queue = List[Int]()
	var seen_types = Set[UInt32]()
	by_name := build_concrete_method_map(module)

	for fi in 0..n {
		f := module.funcs[fi]
		is_root := (
			f.name == "main"
			or f.is_extern
			or (
				f.exported
				and (
					not has_main
					or (
						not is_mangled_module_fn(f.name)
						and not f.name.starts_with("__")
					)
				)
			)
		)
		if is_root {
			mark_live_fn(fi.to_int_wrapping(), n.to_int_wrapping(), is_live, queue)
		}
	}

	var qhead = 0

	while qhead < queue.length().to_int_wrapping() {
		fi := queue[qhead]
		qhead += 1

		f := module.funcs[fi]
		if f.is_extern or f.blocks.is_empty() { continue }

		mark_live_fn(f.tail_callee, n.to_int_wrapping(), is_live, queue)
		mark_live_type(module, f.ret_type, by_name, seen_types, is_live, queue)
		for lt in f.local_types {
			mark_live_type(module, lt, by_name, seen_types, is_live, queue)
		}

		for blk in f.blocks {
			for id in blk.insts {
				i := id.to_int()
				op := f.ops[i]
				mark_live_type(module, f.tys[i], by_name, seen_types, is_live, queue)

				if op == MOP_CALL or op == MOP_CLOSURE {
					target := f.a[i].to_int()
					mark_live_fn(target, n.to_int_wrapping(), is_live, queue)

					if op == MOP_CLOSURE {
						mark_live_by_name(
							by_name, "__fn_slot_drop", n.to_int_wrapping(), is_live,
							queue
						)
						mark_live_by_name(
							by_name, "__env_free", n.to_int_wrapping(), is_live, queue
						)

						if (
							f.b[i] != MIR_NONE
							and f.b[i].to_int() < f.tys.length().to_int_wrapping()
						) {
							env_ty := f.tys[f.b[i].to_int()]
							mark_live_type(
								module, env_ty, by_name, seen_types, is_live, queue
							)
							mark_live_by_name(
								by_name, f"__env_drop_{env_ty}", n.to_int_wrapping(),
								is_live, queue
							)
							mark_live_by_name(
								by_name, f"__env_clone_{env_ty}", n.to_int_wrapping(),
								is_live, queue
							)
						}
					}
				} else if op == MOP_IFACE_CALL {
					ex := f.b[i].to_int()
					target := f.extra[ex + 1].to_int()
					mark_live_fn(target, n.to_int_wrapping(), is_live, queue)
				} else if op == MOP_IFACE_BOX {
					var targets = List[Int]()
					collect_iface_box_targets(module, f, id, by_name, targets)
					for t in targets {
						mark_live_fn(t, n.to_int_wrapping(), is_live, queue)
					}

					cty := f.tys[f.a[i].to_int()]
					mark_live_type(module, cty, by_name, seen_types, is_live, queue)
					mark_live_type(
						module, MIR_TY_STRUCT_BASE + f.b[i], by_name, seen_types,
						is_live, queue
					)
					mark_live_by_name(
						by_name, f"__idrop_{cty}", n.to_int_wrapping(), is_live, queue
					)
					mark_live_by_name(
						by_name, f"__icopy_{cty}", n.to_int_wrapping(), is_live, queue
					)
					mark_live_by_name(
						by_name, f"__ibcopy_{cty}", n.to_int_wrapping(), is_live, queue
					)
					mark_live_by_name(
						by_name, f"__itext_{cty}", n.to_int_wrapping(), is_live, queue
					)
				} else if op == MOP_IFACE_SLOT_DROP or op == MOP_IFACE_TO_STRING {
					mark_live_type(
						module, MIR_TY_STRUCT_BASE + f.b[i], by_name, seen_types,
						is_live, queue
					)
				} else if (
					op == MOP_BOX_COPY_DEEP or op == MOP_BOX_COPY_SHALLOW
					or op == MOP_IFACE_IS
				) {
					mark_live_type(module, f.b[i], by_name, seen_types, is_live, queue)
				} else if op == MOP_ENV_CLONE {
					env_ty := f.b[i]
					mark_live_type(module, env_ty, by_name, seen_types, is_live, queue)
					mark_live_by_name(
						by_name, f"__env_drop_{env_ty}", n.to_int_wrapping(), is_live,
						queue
					)
					mark_live_by_name(
						by_name, f"__env_clone_{env_ty}", n.to_int_wrapping(), is_live,
						queue
					)
				} else if op == MOP_CLOSURE_SLOT_DROP or op == MOP_CLOSURE_BORROW {
					mark_live_by_name(
						by_name, "__fn_slot_drop", n.to_int_wrapping(), is_live, queue
					)
					mark_live_by_name(
						by_name, "__env_free", n.to_int_wrapping(), is_live, queue
					)
				}
			}
		}
	}

	for fi in 0..n {
		if (
			not is_live[fi] and not module.funcs[fi].is_extern
			and not module.funcs[fi].blocks.is_empty()
		) {
			module.funcs[fi].blocks = List[MirBlock]()
		}
	}

	// Clear hook/default references to pruned functions so emitters never reference
	// undefined symbols.
	for si in 0..module.structs.length().to_int_wrapping() {
		for di in 0..module.structs[si].field_default_funcs.length().to_int_wrapping() {
			df := module.structs[si].field_default_funcs[di].to_int() - 1
			if df >= 0 and df < n.to_int_wrapping() and not is_live[df] {
				module.structs[si].field_default_funcs[di.to_uint64_wrapping()] = 0
			}
		}

		if (
			module.structs[si].text_hook_fn != 0
			and not is_live[module.structs[si].text_hook_fn.to_int() - 1]
		) {
			module.structs[si].text_hook_fn = 0
		}
		if (
			module.structs[si].json_hook_fn != 0
			and not is_live[module.structs[si].json_hook_fn.to_int() - 1]
		) {
			module.structs[si].json_hook_fn = 0
		}
		if (
			module.structs[si].eq_hook_fn != 0
			and not is_live[module.structs[si].eq_hook_fn.to_int() - 1]
		) {
			module.structs[si].eq_hook_fn = 0
		}
		if (
			module.structs[si].hash_hook_fn != 0
			and not is_live[module.structs[si].hash_hook_fn.to_int() - 1]
		) {
			module.structs[si].hash_hook_fn = 0
		}
	}

	for ei in 0..module.enums.length().to_int_wrapping() {
		if (
			module.enums[ei].text_hook_fn != 0
			and not is_live[module.enums[ei].text_hook_fn.to_int() - 1]
		) {
			module.enums[ei].text_hook_fn = 0
		}
		if (
			module.enums[ei].json_hook_fn != 0
			and not is_live[module.enums[ei].json_hook_fn.to_int() - 1]
		) {
			module.enums[ei].json_hook_fn = 0
		}
		if (
			module.enums[ei].eq_hook_fn != 0
			and not is_live[module.enums[ei].eq_hook_fn.to_int() - 1]
		) {
			module.enums[ei].eq_hook_fn = 0
		}
		if (
			module.enums[ei].hash_hook_fn != 0
			and not is_live[module.enums[ei].hash_hook_fn.to_int() - 1]
		) {
			module.enums[ei].hash_hook_fn = 0
		}
	}
}
