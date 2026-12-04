// Where values are freed, read off the flow graph. A drop goes where an owner's scope
// ends (or an assignment replaces its value) while the value is still the owner's: the
// move state at that point comes from `compiler/flow`, the same facts that reject use
// after move. A value that is moved on some paths only is dropped under a flag, which
// each move clears. Nothing here matches a name or a text; whatever the graph cannot
// prove (a field moved out of a record) is left alone, which leaks and never frees
// early.
import (
	DropSite from "./facts.ms",
	Facts, ST_LIVE, ST_MAYBE, ST_MOVED, ST_UNINIT, step from "@flow/facts.ms",
	FE_BIND,
	FE_CLOSE,
	FE_COPY,
	FE_END,
	FE_MOVE,
	FE_SET,
	FE_TEMP,
	FE_UNWIND,
	Flow from "@flow/flow.ms",
	HIR_NONE, HK_CALL, HirFunc, HirModule from "@hir/hir.ms",
	is_struct_ty, struct_idx from "@hir/types.ms",
)

// What the lowering needs to place the drops of one function.
export type DropPlan {
	exit_drops List[DropSite]
	overwrite_drops List[DropSite]
	// What a call that may park closes when its task is cancelled there, and the calls.
	unwind_drops List[DropSite]
	unwind_nodes List[UInt32]
	// The fresh values used in place, which die with the statement that makes them.
	temp_nodes List[UInt32]
	// The nodes whose consumer keeps a copy of a value that stays with its owner.
	copy_nodes List[UInt32]
	needs_drop_flag List[Bool]
	// The nodes that read a flagged owner and hand it on: each clears the flag.
	move_nodes List[UInt32]
	owner_locals List[Bool]
	// Scope-close statements that must not run because the resource was moved, and
	// those that run only while its owner still holds it (by statement, the owner's
	// local).
	skip_closes List[UInt32]
	cond_closes Map[UInt32, UInt32]
	owned_boxes Set[UInt32]
	owned_closures Set[UInt32]
}

// A local whose value this function frees: it owns its value (it is not a view of
// another owner, and not a loop name), and a parameter only when taken with `move`.
// Interface locals always own their heap box even when they view another owner's data.
fn owns(hir HirModule, func HirFunc, flow Flow, facts Facts, local Int) Bool {
	if local < func.local_is_ptr.length() and func.local_is_ptr[local] { return false }

	lty := func.local_types[local]
	iface := is_struct_ty(lty) and hir.structs[struct_idx(lty)].is_iface
	if flow.copies[local] or (not iface and facts.alias[local].to_int() != local) {
		return false
	}
	if flow.item_after[local] >= 0 { return false }

	if local < func.param_names.length() {
		if local < func.param_is_var.length() and func.param_is_var[local] { return false }
		return local < func.param_modes.length() and func.param_modes[local] == 1
	}

	return true
}

// Whether some field path below `place` has left it or may have: dropping the whole
// would free that field twice.
fn partly_moved(flow Flow, state List[UInt8], place UInt32) Bool {
	for child in flow.places.children[place.to_int()] {
		st := state[child.to_int()]
		if st != ST_LIVE or partly_moved(flow, state, child) { return true }
	}

	return false
}

// Whether the call at `node` may park its task: a call to a function that does
// (park.ms), or one whose target is not known.
fn may_park(hir HirModule, parks List[Bool], node UInt32) Bool {
	if hir.tag(node) != HK_CALL { return true }

	callee := hir.lhs(node).to_int()
	return callee >= 0 and callee < parks.length() and parks[callee]
}

export fn plan_drops(
	hir HirModule,
	func HirFunc,
	flow Flow,
	facts Facts,
	parks List[Bool],
) DropPlan {
	locals := flow.places.locals
	owners := (0..locals).map(l => owns(hir, func, flow, facts, l))
	var ends = List[DropSite]()
	var sets = List[DropSite]()
	var unwinds = List[DropSite]()
	var unwind_nodes = List[UInt32]()
	var temps = List[UInt32]()
	var copies = List[UInt32]()
	var flagged = (0..locals).map(l => false)
	var skips = List[UInt32]()
	var conds = Map[UInt32, UInt32]()
	var moved = List[Int]()
	var moved_at = List[UInt32]()

	for b in 0..flow.blocks.length() {
		if not facts.reachable[b] { continue }

		var state = facts.entry[b].clone()

		for event in flow.blocks[b].events {
			if event.kind == FE_TEMP {
				temps.append(event.node)
				continue
			}

			if event.kind == FE_COPY {
				copies.append(event.node)
				continue
			}

			if event.kind == FE_UNWIND {
				if may_park(hir, parks, event.node) {
					unwind_nodes.append(event.node)

					for i in 0..locals {
						l := locals - 1 - i
						if not owners[l] { continue }

						st := state[l]
						fresh := (
							st == ST_LIVE
							and not partly_moved(
								flow,
								state,
								l.to_uint32() or 0,
							)
						)

						if fresh or st == ST_MAYBE {
							if st == ST_MAYBE { flagged[l] = true }
							unwinds.append(
								DropSite(
									event.node,
									l.to_uint32() or 0,
									false,
								)
							)
						}
					}
				}

				continue
			}

			local := flow.places.root(event.place).to_int()
			held := event.place.to_int() == local and owners[local]

			if held and (event.kind == FE_END or event.kind == FE_SET) {
				st := state[local]
				fresh := st == ST_LIVE and not partly_moved(flow, state, event.place)

				if fresh or st == ST_MAYBE {
					site := DropSite(event.node, local.to_uint32() or 0, false)
					if st == ST_MAYBE { flagged[local] = true }

					if event.kind == FE_END {
						ends.append(site)
					} else {
						sets.append(site)
					}
				}
			}

			if event.kind == FE_CLOSE and event.place.to_int() == local {
				st := state[local]

				// A field handed on leaves the whole's close unable to run: it would
				// close that field a second time.
				if (
					st == ST_MOVED
					or st == ST_UNINIT
					or (
						st == ST_LIVE
						and partly_moved(
							flow,
							state,
							local.to_uint32() or 0,
						)
					)
				) {
					skips.append(event.node)
				} else if st == ST_MAYBE {
					flagged[local] = true
					conds[event.node] = local.to_uint32() or 0
				}
			}

			takes := (
				event.kind == FE_MOVE
				or (
					event.kind == FE_BIND
					and (facts.taken.get(event.node) or false)
				)
			)

			if held and takes {
				moved.append(local)
				moved_at.append(
					if event.reader != HIR_NONE { event.reader } else { event.node }
				)
			}

			step(flow, facts.taken, state, event)
		}
	}

	move_nodes := (0..moved.length()).filter(
		i => flagged[moved[i]]
	).map(i => moved_at[i])
	return DropPlan(
		exit_drops: flag_sites(ends, flagged),
		overwrite_drops: flag_sites(sets, flagged),
		unwind_drops: flag_sites(unwinds, flagged),
		unwind_nodes: unwind_nodes,
		temp_nodes: temps,
		copy_nodes: copies,
		needs_drop_flag: flagged,
		move_nodes: move_nodes,
		owner_locals: owners,
		skip_closes: skips,
		cond_closes: conds,
		owned_boxes: flow.owned_boxes.clone(),
		owned_closures: flow.owned_closures.clone(),
	)
}

// A site is conditional when its owner needs a flag anywhere: the flag is one local, so
// every drop of the owner reads it.
fn flag_sites(sites List[DropSite], flagged List[Bool]) List[DropSite] {
	return sites.map(
		s => DropSite(s.hir_node, s.local_id, flagged[s.local_id.to_int()])
	)
}
