// Where values are freed, read off the flow graph. A drop goes where an owner's scope
// ends (or an assignment replaces its value) while the value is still the owner's: the
// move state at that point comes from `compiler/flow`, the same facts that reject use
// after move. A value that is moved on some paths only is dropped under a flag, which
// each move clears. Nothing here matches a name or a text; whatever the graph cannot
// prove (a field moved out of a record) is left alone, which leaks and never frees
// early.
import (
	DropSite, is_copy_type from "./facts.ms",
	Facts, ST_LIVE, ST_MAYBE, ST_MOVED, ST_UNINIT, owner_of, step from "@flow/facts.ms",
	FE_BIND,
	FE_CLOSE,
	FE_COPY,
	FE_END,
	FE_MOVE,
	FE_SET,
	FE_TEMP,
	FE_UNWIND,
	Flow from "@flow/flow.ms",
	NO_PLACE from "@flow/places.ms",
	HIR_NONE,
	HK_BLOCK,
	HK_CALL,
	HK_EXPR_STMT,
	HK_FIELD_GET,
	HK_IF,
	HK_LOCAL_DEF,
	HirFunc,
	HirModule from "@hir/hir.ms",
	TY_VOID,
	is_fn_ty,
	is_nullable_ty,
	is_struct_ty,
	nullable_inner,
	struct_idx from "@hir/types.ms",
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
	temp_field_moves Set[UInt32]
	place_parent List[UInt32]
	place_field List[UInt32]
	move_targets Map[UInt32, UInt32] = Map[UInt32, UInt32]()
}

// A local whose value this function frees: it owns its value (it is not a view of
// another owner, and not a loop name), and a parameter only when taken with `move`.
// Interface locals always own their heap box even when they view another owner's data.
fn owns(hir HirModule, func HirFunc, flow Flow, facts Facts, local Int) Bool {
	if local < func.local_is_ptr.length() and func.local_is_ptr[local] { return false }

	lty := func.local_types[local]
	iface := is_struct_ty(lty) and hir.structs[struct_idx(lty)].is_iface
	fn_local := is_fn_ty(lty) and local >= func.param_names.length()
	if (
		(flow.copies[local] and not fn_local)
		or (not iface and facts.alias[local].to_int() != local)
	) {
		return false
	}
	if (
		flow.item_after[local] >= 0
		and flow.temp_items.contains(local.to_uint32() or 0)
	) {
		return false
	}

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

// Whether `place` and every tracked descendant place have the same state `want`.
fn all_below(flow Flow, state List[UInt8], place UInt32, want UInt8) Bool {
	if state[place.to_int()] != want { return false }

	for child in flow.places.children[place.to_int()] {
		if not all_below(flow, state, child, want) { return false }
	}
	return true
}

fn find_child(flow Flow, place, field UInt32) UInt32 {
	for child in flow.places.children[place.to_int()] {
		if flow.places.field[child.to_int()] == field { return child }
	}
	return NO_PLACE
}

fn place_key(parent, field UInt32) Int => (parent.to_int() * 65536 + field.to_int())

fn intern_place(
	var place_parent,
	place_field List[UInt32],
	var place_index Map[Int, UInt32],
	parent,
	field UInt32,
) UInt32 {
	key := place_key(parent, field)
	found := place_index.get(key)
	if found != null { return found }

	id := place_parent.length().to_uint32() or 0
	place_parent.append(parent)
	place_field.append(field)
	place_index[key] = id
	return id
}

fn any_flagged_below(flow Flow, flagged List[Bool], place UInt32) Bool {
	idx := place.to_int()
	if idx < flagged.length() and flagged[idx] { return true }

	if idx < flow.places.children.length() {
		for child in flow.places.children[idx] {
			if any_flagged_below(flow, flagged, child) { return true }
		}
	}
	return false
}

fn is_flagged_place(place_parent List[UInt32], flagged List[Bool], place UInt32) Bool {
	var at = place

	while at != NO_PLACE {
		idx := at.to_int()
		if idx < flagged.length() and flagged[idx] { return true }
		if idx >= place_parent.length() { break }

		at = place_parent[idx]
	}

	return false
}

// The field index closed by a single field-close block emitted by HIR
// (`HK_BLOCK([HK_LOCAL_DEF(__cl, HK_FIELD_GET(..., fi)), ...])`), or null.
fn field_of_close_stmt(hir HirModule, stmt UInt32) UInt32? {
	if hir.tag(
		stmt
	) != HK_BLOCK or hir.rhs(stmt) == 0 { return null }

	first := hir.extra[hir.lhs(stmt).to_int()]
	if hir.tag(first) != HK_LOCAL_DEF { return null }

	rhs := hir.rhs(first)
	if hir.tag(rhs) != HK_FIELD_GET { return null }

	return hir.rhs(rhs)
}

fn plan_close_field(
	hir HirModule,
	flow Flow,
	state List[UInt8],
	field_stmt,
	parent_place,
	fi UInt32,
	var flagged List[Bool],
	var skips List[UInt32],
	var conds Map[UInt32, UInt32],
) Bool {
	child := find_child(flow, parent_place, fi)

	if child == NO_PLACE {
		pst := state[parent_place.to_int()]

		if pst == ST_MOVED or pst == ST_UNINIT {
			skips.append(field_stmt)
		} else if pst == ST_MAYBE {
			flagged[parent_place.to_int()] = true
			conds[field_stmt] = parent_place
		}

		return true
	}

	cst := state[child.to_int()]

	if cst == ST_MOVED or cst == ST_UNINIT {
		skips.append(field_stmt)
		return true
	}

	if cst == ST_LIVE and not partly_moved(flow, state, child) { return true }

	if cst == ST_MAYBE and all_below(flow, state, child, ST_MAYBE) {
		flagged[child.to_int()] = true
		conds[field_stmt] = child
		return true
	}

	if not plan_close_children(
		hir,
		flow,
		state,
		field_stmt,
		child,
		1,
		flagged,
		skips,
		conds,
	) {
		skips.append(field_stmt)
	}
	return true
}

fn plan_close_children(
	hir HirModule,
	flow Flow,
	state List[UInt8],
	stmt,
	place UInt32,
	start_idx Int,
	var flagged List[Bool],
	var skips List[UInt32],
	var conds Map[UInt32, UInt32],
) Bool {
	tag := hir.tag(stmt)

	if tag == HK_IF {
		t_blk := hir.extra[hir.rhs(stmt).to_int()]
		return plan_close_children(
			hir,
			flow,
			state,
			t_blk,
			place,
			0,
			flagged,
			skips,
			conds,
		)
	}

	if tag != HK_BLOCK { return false }

	if start_idx == 0 {
		fi := field_of_close_stmt(hir, stmt)
		if fi != null {
			return plan_close_field(
				hir,
				flow,
				state,
				stmt,
				place,
				fi,
				flagged,
				skips,
				conds,
			)
		}
	}

	ex := hir.lhs(stmt).to_int()
	cnt := hir.rhs(stmt).to_int()
	var handled = false

	for i in start_idx..cnt {
		sub := hir.extra[ex + i]
		if hir.tag(sub) == HK_LOCAL_DEF { continue }

		fi := field_of_close_stmt(hir, sub)

		if fi != null {
			if plan_close_field(hir, flow, state, sub, place, fi, flagged, skips, conds) {
				handled = true
			}
		} else if plan_close_children(
			hir,
			flow,
			state,
			sub,
			place,
			0,
			flagged,
			skips,
			conds,
		) {
			handled = true
		}
	}

	return handled
}

fn plan_close_place(
	hir HirModule,
	flow Flow,
	state List[UInt8],
	stmt,
	place UInt32,
	var flagged List[Bool],
	var skips List[UInt32],
	var conds Map[UInt32, UInt32],
) Void {
	st := state[place.to_int()]

	if st == ST_MOVED or st == ST_UNINIT {
		skips.append(stmt)
		return
	}

	if st == ST_LIVE and not partly_moved(flow, state, place) { return }

	if st == ST_MAYBE and all_below(flow, state, place, ST_MAYBE) {
		flagged[place.to_int()] = true
		conds[stmt] = place
		return
	}

	if not plan_close_children(hir, flow, state, stmt, place, 0, flagged, skips, conds) {
		skips.append(stmt)
	}
}

// Whether `stmt` directly calls a `fn move T.close()` (which takes ownership of and
// drops the receiver itself, so the enclosing scope must not emit a second `MOP_DROP`).
fn is_move_close_stmt(hir HirModule, stmt UInt32) Bool {
	if stmt == HIR_NONE { return false }

	expr := if hir.tag(stmt) == HK_EXPR_STMT {
		hir.lhs(stmt)
	} else {
		stmt
	}
	if expr == HIR_NONE or hir.tag(
		expr
	) != HK_CALL { return false }

	callee := hir.lhs(expr).to_int()
	if callee >= hir.funcs.length() { return false }

	cf := hir.funcs[callee]
	if cf.name.starts_with(
		"__struct_close_"
	) { return false }

	return cf.param_is_var.is_empty() or not cf.param_is_var[0]
}

fn record_drop(move site DropSite, is_end Bool, var ends, sets List[DropSite]) Void {
	if is_end {
		ends.append(site)
	} else {
		sets.append(site)
	}
}

fn plan_drop_place(
	hir HirModule,
	flow Flow,
	state List[UInt8],
	node,
	place,
	ty UInt32,
	is_end Bool,
	var place_parent,
	place_field List[UInt32],
	var place_index Map[Int, UInt32],
	var flagged List[Bool],
	var ends,
	sets List[DropSite],
) Void {
	st := state[place.to_int()]
	if st == ST_MOVED or st == ST_UNINIT { return }

	if st == ST_LIVE and not partly_moved(flow, state, place) {
		record_drop(DropSite(node, place, false), is_end, ends, sets)
		return
	}

	if st == ST_MAYBE and all_below(flow, state, place, ST_MAYBE) {
		flagged[place.to_int()] = true
		record_drop(DropSite(node, place, true), is_end, ends, sets)
		return
	}

	var inner = ty
	if is_nullable_ty(inner) { inner = nullable_inner(inner) }
	if not is_struct_ty(inner) { return }

	st_info := hir.structs[struct_idx(inner)]
	if st_info.is_iface or st_info.is_word { return }

	var fi = st_info.field_types.length() - 1

	while fi >= 0 {
		if fi < st_info.field_is_ptr.length() and st_info.field_is_ptr[fi] {
			fi -= 1
			continue
		}

		if fi < st_info.field_borrows.length() and st_info.field_borrows[fi] {
			fi -= 1
			continue
		}

		fty := st_info.field_types[fi]

		if is_copy_type(fty) {
			fi -= 1
			continue
		}

		fiu := fi.to_uint32() or 0
		child := find_child(flow, place, fiu)

		if child == NO_PLACE {
			fp := intern_place(place_parent, place_field, place_index, place, fiu)
			if st == ST_MAYBE { flagged[place.to_int()] = true }
			record_drop(DropSite(node, fp, st == ST_MAYBE), is_end, ends, sets)
		} else {
			plan_drop_place(
				hir,
				flow,
				state,
				node,
				child,
				fty,
				is_end,
				place_parent,
				place_field,
				place_index,
				flagged,
				ends,
				sets,
			)
		}

		fi -= 1
	}
}

fn field_place_type(hir HirModule, flow Flow, func HirFunc, place UInt32) UInt32 {
	var chain = List[UInt32]()
	var at = place

	while at.to_int() < flow.places.parent.length() {
		p := flow.places.parent[at.to_int()]
		if p == NO_PLACE { break }

		chain.append(flow.places.field[at.to_int()])
		at = p
	}

	root := at.to_int()
	if root >= func.local_types.length() { return TY_VOID }

	var cur_ty = func.local_types[root]
	var ci = chain.length() - 1

	while ci >= 0 {
		if is_nullable_ty(cur_ty) { cur_ty = nullable_inner(cur_ty) }
		if not is_struct_ty(cur_ty) { return TY_VOID }

		sid := struct_idx(cur_ty)
		fi := chain[ci].to_int()
		if fi >= hir.structs[sid].field_types.length() { return TY_VOID }

		cur_ty = hir.structs[sid].field_types[fi]
		ci -= 1
	}

	return cur_ty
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
	places_count := flow.places.count()
	var flagged = (0..places_count).map(_p => false)
	var place_parent = flow.places.parent.clone()
	var place_field = flow.places.field.clone()
	var place_index = flow.places.index.clone()
	var skips = List[UInt32]()
	var conds = Map[UInt32, UInt32]()
	var moved = List[UInt32]()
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
			is_var_param := (
				local < func.param_is_var.length()
				and func.param_is_var[local]
			)
			held := (
				event.place.to_int() == local
				and (
					owners[local]
					or (
						event.kind == FE_SET
						and is_var_param
						and not is_copy_type(
							func.local_types[local]
						)
					)
				)
			)

			if held and (event.kind == FE_END or event.kind == FE_SET) {
				plan_drop_place(
					hir,
					flow,
					state,
					event.node,
					event.place,
					func.local_types[local],
					event.kind == FE_END,
					place_parent,
					place_field,
					place_index,
					flagged,
					ends,
					sets,
				)
			} else if (
				event.kind == FE_SET
				and event.place.to_int() != local
				and (owners[local] or is_var_param)
			) {
				fty := field_place_type(hir, flow, func, event.place)
				if not is_copy_type(fty) {
					plan_drop_place(
						hir,
						flow,
						state,
						event.node,
						event.place,
						fty,
						false,
						place_parent,
						place_field,
						place_index,
						flagged,
						ends,
						sets,
					)
				}
			}

			if (
				event.kind == FE_CLOSE
				and event.place.to_int() == local
				and not func.name.starts_with("__struct_close_")
			) {
				plan_close_place(
					hir,
					flow,
					state,
					event.node,
					event.place,
					flagged,
					skips,
					conds,
				)
				if is_move_close_stmt(hir, event.node) {
					state[local] = ST_MOVED
				}
			}

			takes := (
				event.kind == FE_MOVE
				or (
					event.kind == FE_BIND
					and (facts.taken.get(event.node) or false)
				)
			)
			aliased_owner := if event.place.to_int() < flow.places.locals {
				owner_of(facts.alias, event.place)
			} else {
				event.place
			}
			move_place := if (
				takes
				and event.place.to_int() < flow.places.locals
				and (
					event.kind != FE_MOVE
					or facts.soft[event.place.to_int()]
				)
				and aliased_owner != event.place
				and not flow.kept[aliased_owner.to_int()]
			) {
				aliased_owner
			} else {
				event.place
			}
			move_root := flow.places.root(move_place).to_int()

			if owners[move_root] and takes {
				moved.append(move_place)
				moved_at.append(
					if event.reader != HIR_NONE { event.reader } else { event.node }
				)
			}

			step(flow, facts.taken, facts.alias, facts.soft, state, event)
		}
	}

	var move_nodes = List[UInt32]()
	var move_targets = Map[UInt32, UInt32]()

	for i in 0..moved.length() {
		if any_flagged_below(flow, flagged, moved[i]) {
			move_nodes.append(moved_at[i])
			move_targets[moved_at[i]] = moved[i]
		}
	}

	return DropPlan(
		exit_drops: flag_sites(ends, place_parent, flagged),
		overwrite_drops: flag_sites(sets, place_parent, flagged),
		unwind_drops: flag_sites(unwinds, place_parent, flagged),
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
		temp_field_moves: flow.temp_field_moves.clone(),
		place_parent: place_parent,
		place_field: place_field,
		move_targets: move_targets,
	)
}

// A site is conditional when its owner (or an ancestor place) needs a flag anywhere.
fn flag_sites(
	sites List[DropSite],
	place_parent List[UInt32],
	flagged List[Bool],
) List[DropSite] {
	return sites.map(
		s => DropSite(
			s.hir_node,
			s.local_id,
			is_flagged_place(place_parent, flagged, s.local_id),
		)
	)
}
