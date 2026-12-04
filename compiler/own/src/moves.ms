// Move diagnostics read off the flow graph: a move is an error when the value it hands
// on, or a view of it, is used later on some path, and when what is moved is a view and
// not an owner. This is the whole use-after-move rule; the walk over HIR it replaces
// carried the same state by hand.
import (
	type_looks from "@flow/copies.ms",
	Facts, NO_USE, back_step, live_out, overlap_use from "@flow/facts.ms",
	FE_BIND,
	FE_COPY,
	FE_MOVE,
	FE_MUTATE,
	FE_SET,
	FE_TEMP,
	FE_UNWIND,
	Flow,
	captures_changed from "@flow/flow.ms",
	NO_PLACE from "@flow/places.ms",
	HIR_NONE, HK_CLOSURE, HirFunc, HirModule from "@hir/hir.ms",
	is_struct_ty, struct_idx from "@hir/types.ms",
	LineTable from "@syntax/diag.ms",
	Diagnostic from "@syntax/span.ms",
)

// `line:column` of `node`, or empty when the module's line table is not at hand.
fn where(hir HirModule, tables List[LineTable], node UInt32) String {
	span := hir.span(node)
	file := span.file.to_int()
	if file >= tables.length() { return "" }

	at := tables[file].line_col(span.start)
	return f"{at.line}:{at.column}"
}

// Whether nothing reads the value after this point except through `local`: the owner
// and every other view of it are finished, so the last name may take the value.
fn last_name(flow Flow, facts Facts, row List[UInt32], owner, local UInt32) Bool {
	if overlap_use(flow, row, owner) != NO_USE { return false }

	places := flow.places.count()

	for view in 0..flow.places.locals {
		if view == local.to_int() or facts.alias[view] != owner { continue }
		if row[places + view] != NO_USE { return false }
	}

	return true
}

fn is_iface_ty(hir HirModule, ty UInt32) Bool {
	return is_struct_ty(ty) and hir.structs[struct_idx(ty)].is_iface
}

export type Moves {
	diags List[Diagnostic]
	// For a closure body: the environment fields running it changes.
	changed List[UInt32]
}

export fn check_moves(
	hir HirModule,
	func HirFunc,
	flow Flow,
	facts Facts,
	tables List[LineTable],
	closure_at UInt32,
	reported_try,
	reported_held Set[UInt32] = Set[UInt32](),
) Moves {
	var diags = List[Diagnostic]()
	locals := flow.places.locals
	places := flow.places.count()

	for b in 0..flow.blocks.length() {
		if not facts.reachable[b] { continue }

		var row = live_out(flow, facts.live_in, b)
		var e = flow.blocks[b].events.length()

		while e > 0 {
			e -= 1

			event := flow.blocks[b].events[e]
			if (
				event.kind == FE_UNWIND
				or event.kind == FE_TEMP
				or event.kind == FE_COPY
			) { continue }

			whole := flow.places.root(event.place)
			local := whole.to_int()
			owner := facts.alias[local]
			taking := (
				event.kind == FE_MOVE
				or (
					event.kind == FE_BIND
					and (facts.taken.get(event.node) or false)
				)
			)
			changing := event.kind == FE_MUTATE or event.kind == FE_SET

			if (taking or changing) and not flow.copies[local] {
				name := func.local_names[local]

				if (
					taking
					and closure_at != HIR_NONE
					and event.place == whole
					and owner.to_int() == 0
					and local != 0
				) {
					// A capture of a closure body belongs to the closure, which can run
					// again.
					diags.append(
						Diagnostic(
							"ownership",
							hir.span(event.node).clone(),
							f"`{name}` is moved here but used again when the closure at {where(hir, tables, closure_at)} that captures it runs again; a value has one owner, so move it only at its last use, or pass `{name}.clone()` if the original is still needed",
						)
					)
				} else if (
					taking
					and event.place == whole
					and hir.tag(event.node) == HK_CLOSURE
					and type_looks(hir, func.local_types[local])
				) {
					diags.append(
						Diagnostic(
							"ownership",
							hir.span(event.node).clone(),
							f"this closure outlives the statement but captures `{name}`, which looks at a value another binding owns; capture a `.clone()` of the part it needs, or keep the closure local",
						)
					)
				} else if (
					taking
					and event.place == whole
					// A temporary the compiler made reads its value in place.
					and not (flow.temps[local] and owner != whole)
					and (owner != whole or flow.kept[local])
					// A record that holds a `&` field is its own value: it can move,
					// but not outlive what it looks at.
					and (
						flow.kept[local]
						or not type_looks(
							hir,
							func.local_types[local],
						)
					)
					and not (
						flow.kept[local]
						and func.param_modes[local] == 2
						and flow.returned.contains(event.node)
					)
					and not (
						(
							facts.soft[local]
							or flow.temps[owner.to_int()]
						)
						and not flow.kept[local]
						and last_name(
							flow,
							facts,
							row,
							owner,
							whole,
						)
					)
					and not reported_try.contains(event.node)
					and not (
						flow.returned.contains(event.node)
						and owner.to_int() < func.param_modes.length()
						and func.param_modes[
							owner.to_int()
						] == 2
						and is_iface_ty(hir, hir.ty(event.node))
					)
				) {
					message := if hir.tag(event.node) == HK_CLOSURE {
						f"this closure outlives the statement but captures `{name}`, which is borrowed, not owned; bind `own := {name}.clone()` before the closure and capture `own` instead"
					} else {
						f"`{name}` is a view of another value, not an owner, and cannot be moved here; take the owner with `move`, or pass `{name}.clone()`"
					}
					diags.append(
						Diagnostic(
							"ownership",
							hir.span(event.node).clone(),
							message,
						)
					)
				} else if owner == whole {
					// A view of this value read later: the value cannot move or change.
					for view in 0..locals {
						if (
							view == local
							or facts.alias[
								view
							].to_int() != local
							or flow.temps[view]
						) { continue }
						if row[places + view] == NO_USE { continue }

						// A view of one field survives a change of another.
						at := facts.source[view]
						if (
							at != NO_PLACE
							and flow.places.root(
								at
							) == whole
							and not flow.places.within(
								at,
								event.place,
							)
							and not flow.places.within(
								event.place,
								at,
							)
						) { continue }

						verb := if taking { "move" } else { "change" }
						alias := func.local_names[view]
						at := where(hir, tables, facts.bound[view])
						how := if flow.mutable[view] { "mutable borrow" } else { "binding of a part of it" }
						diags.append(
							Diagnostic(
								"ownership",
								hir.span(
									event.node
								).clone(),
								f"cannot {verb} `{name}` while `{alias}` borrows it ({how}, at {at}); finish using `{alias}` before this, or give `{alias}` its own value by ending its initializer with `.clone()`",
							)
						)
					}

					used := overlap_use(flow, row, event.place)

					if taking and event.place == whole and used != NO_USE {
						pos := where(hir, tables, used)
						later := if used == event.node {
							" on the next loop iteration"
						} else if pos.is_empty() {
							""
						} else {
							f" at {pos}"
						}
						message := if hir.tag(event.node) == HK_CLOSURE {
							f"this closure outlives the statement, so it takes `{name}` with it, but `{name}` is used again{later}; capture `{name}.clone()` to keep the original"
						} else {
							f"`{name}` is moved here but used again{later}; a value has one owner, so move it only at its last use, or pass `{name}.clone()` if the original is still needed"
						}
						diags.append(
							Diagnostic(
								"ownership",
								hir.span(
									event.node
								).clone(),
								message,
							)
						)
					}
				}
			}

			back_step(flow, facts.alias, row, event)
		}
	}

	for at in flow.held_borrows {
		if reported_held.contains(
			at
		) { continue }

		diags.append(
			Diagnostic(
				"ownership",
				hir.span(at).clone(),
				"a `var` or field owns its value and cannot hold a borrow of another one; take the owner with `move`, or write `.clone()`",
			)
		)
	}

	return Moves(diags, captures_changed(flow))
}
