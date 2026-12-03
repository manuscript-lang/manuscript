// Facts over a `Flow`:
// * which locals are views (an alias names the owner a local looks at) and which
//   bindings take their source instead;
// * for each block start, the earliest later use of each owner (backward liveness, as
//   the C ownership pass asks: is this move the last use?);
// * for each block start, the move state of every place (forward).
// Consumers replay a block's events with `step` and `back_step`; nothing here emits a
// diagnostic or a drop.
import (
	Event,
	FE_BIND,
	FE_DEF,
	FE_END,
	FE_LOOK,
	FE_MOVE,
	FE_MUTATE,
	FE_READ,
	FE_SET,
	Flow from "./flow.ms",
	NO_PLACE from "./places.ms",
)

export ST_UNINIT UInt8 := 0
export ST_LIVE UInt8 := 1
export ST_MOVED UInt8 := 2
export ST_MAYBE UInt8 := 3
// "No later use".
export NO_USE UInt32 := 4294967295

// The state where two paths meet. A path on which the place was never defined adds
// nothing to a path on which it was moved.
export fn join_state(a, b UInt8) UInt8 {
	if a == b { return a }
	if a == ST_UNINIT and b == ST_MOVED { return ST_UNINIT }
	if b == ST_UNINIT and a == ST_MOVED { return ST_UNINIT }

	return ST_MAYBE
}

export type Facts {
	// The owner each local names: itself, or the local it is a view of.
	alias List[UInt32]
	// The FE_BIND nodes whose binding takes its source (a `var` at the source's last
	// use) instead of viewing it.
	taken Map[UInt32, Bool]
	// The binding statement that last made each view, or NO_USE.
	bound List[UInt32]
	// The state of each place when control enters each block; empty for a block no
	// path reaches.
	entry List[List[UInt8]]
	// For each block and owner: the node of the earliest use after the block starts,
	// or NO_USE.
	live_in List[List[UInt32]]
}

fn set_below(flow Flow, var state List[UInt8], place UInt32, to UInt8) Void {
	state[place.to_int()] = to
	for child in flow.places.children[place.to_int()] {
		set_below(flow, state, child, to)
	}
}

// Applies one event to the state of every place.
export fn step(
	flow Flow,
	taken Map[UInt32, Bool],
	var state List[UInt8],
	event Event,
) Void {
	if event.kind == FE_DEF or event.kind == FE_SET {
		set_below(flow, state, event.place, ST_LIVE)
	} else if event.kind == FE_MOVE {
		set_below(flow, state, event.place, ST_MOVED)
	} else if event.kind == FE_END {
		set_below(flow, state, event.place, ST_UNINIT)
	} else if event.kind == FE_BIND or event.kind == FE_LOOK {
		set_below(flow, state, event.into, ST_LIVE)
		if taken.get(event.node) or false {
			set_below(flow, state, event.place, ST_MOVED)
		}
	}
}

// A liveness row holds, for each local, the earliest later use of it by its own name
// when it owns its value (index `local`) or as a view (index `locals + local`).
fn use_slot(flow Flow, alias List[UInt32], place UInt32) Int {
	local := flow.places.root(place)
	if alias[local.to_int()] == local { return local.to_int() }

	return flow.places.locals + local.to_int()
}

// Applies one event, walking backward, to the earliest later use of each owner.
export fn back_step(
	flow Flow,
	alias List[UInt32],
	var row List[UInt32],
	event Event,
) Void {
	locals := flow.places.locals

	if event.kind == FE_DEF or event.kind == FE_SET {
		if event.place == flow.places.root(event.place) {
			row[event.place.to_int()] = NO_USE
			row[locals + event.place.to_int()] = NO_USE
		}
	} else if event.kind == FE_BIND or event.kind == FE_LOOK {
		into := event.into.to_int()
		row[into] = NO_USE
		row[locals + into] = NO_USE
		row[use_slot(flow, alias, event.place)] = event.node
	} else if event.kind == FE_READ or event.kind == FE_MOVE or event.kind == FE_MUTATE {
		row[use_slot(flow, alias, event.place)] = event.node
	}
}

// The earliest use after the end of `block`: what its successors need.
export fn live_out(flow Flow, live List[List[UInt32]], block Int) List[UInt32] {
	size := flow.places.locals * 2
	var row = (0..size).map(l => NO_USE)
	for next in flow.blocks[block].succs {
		for l in 0..size {
			if row[l] == NO_USE { row[l] = live[next][l] }
		}
	}
	return row
}

// The earliest use of `owner` by its own name after event `index` of `block`, or
// NO_USE.
export fn next_use(
	flow Flow,
	alias List[UInt32],
	live List[List[UInt32]],
	block,
	index Int,
	owner UInt32,
) UInt32 {
	var row = live_out(flow, live, block)
	var e = flow.blocks[block].events.length()

	while e > index + 1 {
		e -= 1
		back_step(flow, alias, row, flow.blocks[block].events[e])
	}

	return row[owner.to_int()]
}

// Backward liveness to a fixed point.
fn liveness(flow Flow, alias List[UInt32]) List[List[UInt32]] {
	size := flow.places.locals * 2
	var live = flow.blocks.map(b => (0..size).map(l => NO_USE))
	var changed = true

	while changed {
		changed = false

		var b = flow.blocks.length()

		while b > 0 {
			b -= 1

			var row = live_out(flow, live, b)
			var e = flow.blocks[b].events.length()

			while e > 0 {
				e -= 1
				back_step(flow, alias, row, flow.blocks[b].events[e])
			}

			for l in 0..size {
				// Only whether a use exists decides; the witness is whichever came
				// first.
				if (row[l] == NO_USE) != (live[b][l] == NO_USE) {
					live[b] = row
					changed = true
					break
				}
			}
		}
	}

	return live
}

// Follows aliases to the owner.
fn owner_of(alias List[UInt32], local UInt32) UInt32 {
	var at = local
	while alias[at.to_int()] != at {
		at = alias[at.to_int()]
	}
	return at
}

// Which locals view which owner. A binding views its source unless it is a `var`
// taking the source at the source's last use; a name bound to different owners on
// different paths owns its value.
fn resolve_views(flow Flow) Facts {
	locals := flow.places.locals
	var alias = (0..locals).map(l => l.to_uint32() or 0)
	var taken = Map[UInt32, Bool]()
	var conflict = (0..locals).map(l => false)
	var bound = (0..locals).map(l => NO_USE)

	// Pass 1: every binding that is not a `var` is a view.
	for block in flow.blocks {
		for event in block.events {
			if (
				(event.kind != FE_BIND and event.kind != FE_LOOK)
				or (
					event.kind == FE_BIND
					and flow.mutable[event.into.to_int()]
				)
			) { continue }

			owner := owner_of(alias, flow.places.root(event.place))
			into := event.into.to_int()

			if conflict[into] or (alias[into] != event.into and alias[into] != owner) {
				alias[into] = event.into
				conflict[into] = true
			} else if owner != event.into {
				alias[into] = owner
				bound[into] = event.node
			}
		}
	}

	// Pass 2: a `var` binding takes its source when nothing reads the source later.
	first := liveness(flow, alias)

	for b in 0..flow.blocks.length() {
		for i in 0..flow.blocks[b].events.length() {
			event := flow.blocks[b].events[i]
			if event.kind != FE_BIND or not flow.mutable[event.into.to_int()] { continue }

			owner := owner_of(alias, flow.places.root(event.place))
			can_take := (
				alias[owner.to_int()] == owner
				and not flow.kept[owner.to_int()]
				and event.place == owner
			)

			if can_take and next_use(flow, alias, first, b, i, owner) == NO_USE {
				taken[event.node] = true
			} else if (
				owner != event.into
				and not flow.kept[owner.to_int()]
				and not (
					event.place != owner
					and flow.parts_kept[owner.to_int()]
				)
			) {
				alias[event.into.to_int()] = owner
				bound[event.into.to_int()] = event.node
			}
		}
	}

	// Alias chains settle on the final owner.
	for l in 0..locals {
		alias[l] = owner_of(alias, l.to_uint32() or 0)
	}
	return Facts(alias, taken, bound, List[List[UInt8]](), List[List[UInt32]]())
}

export fn analyze(flow Flow) Facts {
	var views = resolve_views(flow)
	count := flow.places.count()
	var entry = flow.blocks.map(b => List[UInt8]())
	entry[0] = (0..count).map(p => ST_UNINIT)

	var work = [0]

	while not work.is_empty() {
		block := work.pop() or 0
		var state = entry[block].clone()
		for event in flow.blocks[block].events {
			step(flow, views.taken, state, event)
		}

		for next in flow.blocks[block].succs {
			if entry[next].is_empty() {
				entry[next] = state.clone()
				work.append(next)
				continue
			}

			var changed = false

			for p in 0..count {
				joined := join_state(entry[next][p], state[p])

				if joined != entry[next][p] {
					entry[next][p] = joined
					changed = true
				}
			}

			if changed { work.append(next) }
		}
	}

	var facts = views
	facts.entry = entry
	facts.live_in = liveness(flow, facts.alias)
	return facts
}
