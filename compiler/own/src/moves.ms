// Move diagnostics read off the flow graph: a move is an error when the value it hands
// on, or a view of it, is used later on some path, and when what is moved is a view and
// not an owner. This is the whole use-after-move rule; the walk over HIR it replaces
// carried the same state by hand.
import (
	NO_USE, analyze, back_step, live_out from "@flow/facts.ms",
	FE_BIND, FE_MOVE, FE_MUTATE, FE_SET, Flow, build, cloned_of from "@flow/flow.ms",
	HIR_NONE,
	HK_CLOSURE,
	HK_FIELD_GET,
	HK_IFACE_BOX,
	HK_LIST_GET,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HirFunc,
	HirModule from "@hir/hir.ms",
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

// The local a use node names: a name, a field path of one, or the source a binding
// statement reads. NO_USE when it names none.
fn used_local(hir HirModule, node UInt32) UInt32 {
	tag := hir.tag(node)
	if tag == HK_LOCAL_GET or tag == HK_LOCAL_ADDR or tag == HK_FIELD_GET {
		return if tag == HK_FIELD_GET {
			used_local(hir, hir.lhs(node))
		} else {
			hir.lhs(node)
		}
	}

	if tag == HK_LOCAL_DEF or tag == HK_LOCAL_SET {
		var value = hir.rhs(node)
		if hir.tag(value) == HK_IFACE_BOX {
			value = hir.lhs(value)
		}
		if hir.tag(value) == HK_LIST_GET { value = hir.lhs(value) }
		return used_local(hir, value)
	}

	return NO_USE
}

export fn check_moves(
	hir HirModule,
	func HirFunc,
	cloned List[Bool],
	tables List[LineTable],
) List[Diagnostic] {
	var diags = List[Diagnostic]()
	flow := build(hir, func, cloned.clone())
	facts := analyze(flow)
	locals := flow.places.locals

	for b in 0..flow.blocks.length() {
		if facts.entry[b].is_empty() { continue }

		var row = live_out(flow, facts.live_in, b)
		var e = flow.blocks[b].events.length()

		while e > 0 {
			e -= 1

			event := flow.blocks[b].events[e]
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
					and event.place == whole
					and (owner != whole or flow.kept[local])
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
					seen := row[locals + local]

					if seen != NO_USE {
						view := used_local(hir, seen)

						if view != NO_USE and view != whole {
							verb := if taking { "move" } else { "change" }
							alias := func.local_names[view.to_int()]
							at := where(hir, tables, facts.bound[view.to_int()])
							how := if flow.mutable[view.to_int()] { "mutable borrow" } else { "binding of a part of it" }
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
					}

					used := row[local]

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

	return diags
}
