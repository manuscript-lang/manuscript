// Facts over a `Flow`: the move state of every place at the start of each block, and
// which locals are still read afterwards. Consumers replay a block's events with
// `step` to know the state before any one event; nothing here emits a diagnostic or a
// drop.
import (
	Event, FE_DEF, FE_END, FE_MOVE, FE_MUTATE, FE_READ, Flow from "./flow.ms",
	NO_PLACE from "./places.ms",
)

export ST_UNINIT UInt8 := 0
export ST_LIVE UInt8 := 1
export ST_MOVED UInt8 := 2
export ST_MAYBE UInt8 := 3

// The state where two paths meet. A path on which the place was never defined adds
// nothing to a path on which it was moved.
export fn join_state(a, b UInt8) UInt8 {
	if a == b { return a }
	if a == ST_UNINIT and b == ST_MOVED { return ST_UNINIT }
	if b == ST_UNINIT and a == ST_MOVED { return ST_UNINIT }

	return ST_MAYBE
}

export type Facts {
	// The state of each place when control enters each block; empty for a block no
	// path reaches.
	entry List[List[UInt8]]
	// Whether each local is read after the start of each block.
	live_in List[List[Bool]]
}

fn set_below(flow Flow, var state List[UInt8], place UInt32, to UInt8) Void {
	state[place.to_int()] = to
	for child in flow.places.children[place.to_int()] {
		set_below(flow, state, child, to)
	}
}

// Applies one event to the state of every place.
export fn step(flow Flow, var state List[UInt8], event Event) Void {
	if event.kind == FE_DEF {
		set_below(flow, state, event.place, ST_LIVE)
	} else if event.kind == FE_MOVE {
		set_below(flow, state, event.place, ST_MOVED)
	} else if event.kind == FE_END {
		set_below(flow, state, event.place, ST_UNINIT)
	}
}

// A place is unusable when it, a path below it, or a path above it has been moved.
export fn unusable(flow Flow, state List[UInt8], place UInt32) Bool {
	var at = place

	while true {
		st := state[at.to_int()]
		if st == ST_MOVED or st == ST_MAYBE { return true }
		if flow.places.parent[at.to_int()] == NO_PLACE { break }

		at = flow.places.parent[at.to_int()]
	}

	return below_moved(flow, state, place)
}

fn below_moved(flow Flow, state List[UInt8], place UInt32) Bool {
	for child in flow.places.children[place.to_int()] {
		st := state[child.to_int()]
		if st == ST_MOVED or st == ST_MAYBE { return true }
		if below_moved(flow, state, child) { return true }
	}

	return false
}

// The state after the last event of `block` starting from `state`.
fn run(flow Flow, block Int, var state List[UInt8]) Void {
	for event in flow.blocks[block].events {
		step(flow, state, event)
	}
}

export fn analyze(flow Flow) Facts {
	count := flow.places.count()
	var entry = List[List[UInt8]]()
	for _b in 0..flow.blocks.length() {
		entry.append(List[UInt8]())
	}

	var start = List[UInt8]()
	for _p in 0..count { start.append(ST_UNINIT) }
	entry[0] = start

	var work = [0]

	while not work.is_empty() {
		block := work.pop() or 0
		var state = entry[block].clone()
		run(flow, block, state)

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

	return Facts(entry, liveness(flow))
}

// Backward: a local is live at a block start when some path reads it before giving
// it a new value.
fn liveness(flow Flow) List[List[Bool]] {
	locals := flow.places.locals
	var live = List[List[Bool]]()

	for _b in 0..flow.blocks.length() {
		var row = List[Bool]()
		for _l in 0..locals { row.append(false) }
		live.append(row)
	}

	var changed = true

	while changed {
		changed = false

		var b = flow.blocks.length()

		while b > 0 {
			b -= 1

			var row = List[Bool]()
			for l in 0..locals { row.append(false) }
			for next in flow.blocks[b].succs {
				for l in 0..locals {
					if live[next][l] { row[l] = true }
				}
			}

			var e = flow.blocks[b].events.length()

			while e > 0 {
				e -= 1

				event := flow.blocks[b].events[e]
				root := flow.places.root(event.place).to_int()

				if event.kind == FE_DEF and event.place.to_int() == root {
					row[root] = false
				} else if (
					event.kind == FE_READ
					or event.kind == FE_MOVE
					or event.kind == FE_MUTATE
				) {
					row[root] = true
				}
			}

			for l in 0..locals {
				if row[l] != live[b][l] {
					live[b] = row
					changed = true
					break
				}
			}
		}
	}

	return live
}
