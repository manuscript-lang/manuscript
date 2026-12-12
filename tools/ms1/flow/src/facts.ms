// Facts over a `Flow`:
// * which locals are views (an alias names the owner a local looks at) and which
//   bindings take their source instead;
// * for each block start, the earliest later use of each owner (backward liveness, as
//   the C ownership pass asks: is this move the last use?);
// * for each block start, the move state of every place (forward).
// Consumers replay a block's events with `step` and `back_step`; nothing here emits a
// diagnostic or a drop.
import (
	EXIT_BLOCK,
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
	// The place each view was bound from, so a change elsewhere in the owner is not a
	// change of the view.
	source List[UInt32]
	// Views bound only by naming a whole value, so the last name of a value may take
	// it: not a look at an entry, a field or a call's `&` result.
	soft List[Bool]
	// The state of each place when control enters each block; empty for a block no
	// path reaches (or when the function has zero places — check `reachable`).
	entry List[List[UInt8]]
	// Whether control can reach each block from entry (block 0).
	reachable List[Bool]
	// For each block and owner: the node of the earliest use after the block starts,
	// or NO_USE.
	live_in List[List[UInt32]]
	// Additional owners borrowed by a view local (e.g. a call with multiple `hold`
	// args).
	extra_aliases Map[Int, List[UInt32]] = Map[Int, List[UInt32]]()
}

fn set_below(flow &Flow, var state &List[UInt8], place UInt32, to UInt8) Void {
	state[place.to_int().to_uint64_wrapping()] = to
	for child in flow.places.children[place.to_int()] {
		set_below(flow, state, child, to)
	}
}

// Applies one event to the state of every place.
export fn step(
	flow &Flow, taken &Map[UInt32, Bool], alias &List[UInt32], soft &List[Bool],
	var state &List[UInt8], event &Event
) Void {
	if event.kind == FE_DEF or event.kind == FE_SET {
		set_below(flow, state, event.place, ST_LIVE)
	} else if event.kind == FE_MOVE {
		set_below(flow, state, event.place, ST_MOVED)

		root := flow.places.root(event.place)
		local := root.to_int()
		owner := owner_of(alias, root)
		if (owner != root and soft[local] and not flow.kept[owner.to_int()]) {
			set_below(flow, state, owner, ST_MOVED)
		}
	} else if event.kind == FE_END {
		set_below(flow, state, event.place, ST_UNINIT)
	} else if event.kind == FE_BIND or event.kind == FE_LOOK {
		set_below(flow, state, event.into, ST_LIVE)

		if taken.get(event.node) or false {
			set_below(flow, state, event.place, ST_MOVED)

			if event.place.to_int() < flow.places.locals {
				owner := owner_of(alias, event.place)
				if owner != event.place and not flow.kept[owner.to_int()] {
					set_below(flow, state, owner, ST_MOVED)
				}
			}
		}
	}
}

// A liveness row holds, for each place, the earliest later use of it by its own name
// (index `place`), and for each view local the earliest later use of the view (index
// `places + local`).
fn row_size(flow &Flow) Int => (flow.places.count() + flow.places.locals)

fn use_slot(flow &Flow, alias &List[UInt32], place UInt32) Int {
	local := flow.places.root(place)
	if alias[local.to_int()] == local { return place.to_int() }

	return flow.places.count() + local.to_int()
}

fn first_of(a, b UInt32) UInt32 => if a < b { a } else { b }

// Forgets the uses of `place` and of every field path below it.
fn kill_below(flow &Flow, var row &List[UInt32], place UInt32) Void {
	row[place.to_int().to_uint64_wrapping()] = NO_USE
	for child in flow.places.children[place.to_int()] {
		kill_below(flow, row, child)
	}
}

fn first_below(flow &Flow, row &List[UInt32], place UInt32) UInt32 {
	var found = row[place.to_int()]
	for child in flow.places.children[place.to_int()] {
		found = first_of(found, first_below(flow, row, child))
	}
	return found
}

// The earliest use in `row` of anything that overlaps `place`: the place itself, a
// path it is part of, or a path below it.
export fn overlap_use(flow &Flow, row &List[UInt32], place UInt32) UInt32 {
	var found = first_below(flow, row, place)
	var up = flow.places.parent[place.to_int()]

	while up != NO_PLACE {
		found = first_of(found, row[up.to_int()])
		up = flow.places.parent[up.to_int()]
	}

	return found
}

// Applies one event, walking backward, to the earliest later use of each place.
export fn back_step(
	flow &Flow, alias &List[UInt32], var row &List[UInt32], event &Event
) Void {
	places := flow.places.count()

	if event.kind == FE_DEF or event.kind == FE_SET {
		kill_below(flow, row, event.place)
		if event.place == flow.places.root(event.place) {
			row[(places + event.place.to_int()).to_uint64_wrapping()] = NO_USE
		}
	} else if event.kind == FE_BIND or event.kind == FE_LOOK {
		into := event.into.to_int()
		kill_below(flow, row, event.into)
		row[(places + into).to_uint64_wrapping()] = NO_USE
		row[use_slot(flow, alias, event.place).to_uint64_wrapping()] = event.node
	} else if event.kind == FE_READ or event.kind == FE_MOVE or event.kind == FE_MUTATE {
		row[use_slot(flow, alias, event.place).to_uint64_wrapping()] = event.node
	}
}

// The earliest use after the end of `block`: what its successors need.
export fn live_out(flow &Flow, live &List[List[UInt32]], block Int) List[UInt32] {
	succs := flow.blocks[block].succs
	if succs.length() == 1 { return live[succs[0]].clone() }

	size := row_size(flow)
	var row = (0..size).map(_l => NO_USE)

	for next in succs {
		src := live[next]
		for l in 0..size {
			if row[l] == NO_USE { row[l.to_uint64_wrapping()] = src[l] }
		}
	}

	return row
}

// Earliest use of a single place slot `< places` after event `index` of `block`.
fn next_use_slot(
	flow &Flow, alias &List[UInt32], live &List[List[UInt32]], block, index Int,
	slot UInt32
) UInt32 {
	slot_i := slot.to_int()
	events := flow.blocks[block].events
	n := events.length()

	for e in (index + 1)..n.to_int_wrapping() {
		ev := events[e]

		if ev.kind == FE_READ or ev.kind == FE_MOVE or ev.kind == FE_MUTATE {
			if use_slot(flow, alias, ev.place) == slot_i { return ev.node }
		} else if ev.kind == FE_BIND or ev.kind == FE_LOOK {
			if use_slot(flow, alias, ev.place) == slot_i { return ev.node }
			if flow.places.within(ev.into, slot) { return NO_USE }
		} else if ev.kind == FE_DEF or ev.kind == FE_SET {
			if flow.places.within(ev.place, slot) { return NO_USE }
		}
	}

	for next in flow.blocks[block].succs {
		v := live[next][slot_i]
		if v != NO_USE { return v }
	}

	return NO_USE
}

fn next_use_below(
	flow &Flow, alias &List[UInt32], live &List[List[UInt32]], block, index Int,
	place UInt32
) UInt32 {
	var found = next_use_slot(flow, alias, live, block, index, place)
	for child in flow.places.children[place.to_int()] {
		found = first_of(found, next_use_below(flow, alias, live, block, index, child))
	}
	return found
}

// The earliest use of anything overlapping `place` after event `index` of `block`, or
// NO_USE.
export fn next_use(
	flow &Flow, alias &List[UInt32], live &List[List[UInt32]], block, index Int,
	place UInt32
) UInt32 {
	var found = next_use_below(flow, alias, live, block, index, place)
	var up = flow.places.parent[place.to_int()]

	while up != NO_PLACE {
		found = first_of(found, next_use_slot(flow, alias, live, block, index, up))
		up = flow.places.parent[up.to_int()]
	}

	return found
}

fn build_preds(flow &Flow) List[List[Int]] {
	n := flow.blocks.length()
	var preds = (0..n).map(_b => List[Int]())
	for b in 0..n {
		for next in flow.blocks[b].succs {
			preds[next].append(b.to_int_wrapping())
		}
	}
	return preds
}

fn record_slot(
	var stamp &List[Int], var val &List[UInt32], var touched &List[Int], gen_id,
	slot Int, node UInt32
) Void {
	if stamp[slot] != gen_id {
		stamp[slot.to_uint64_wrapping()] = gen_id
		touched.append(slot)
	}

	val[slot.to_uint64_wrapping()] = node
}

fn record_kill_below(
	flow &Flow, var stamp &List[Int], var val &List[UInt32], var touched &List[Int],
	gen_id Int, place UInt32
) Void {
	idx := place.to_int()
	record_slot(stamp, val, touched, gen_id, idx, NO_USE)
	for child in flow.places.children[idx] {
		record_kill_below(flow, stamp, val, touched, gen_id, child)
	}
}

// Backward liveness to a fixed point using precomputed per-block transfers and a
// reverse-predecessor worklist.
fn liveness(
	flow &Flow, alias &List[UInt32], preds &List[List[Int]]
) List[List[UInt32]] {
	n := flow.blocks.length()
	size := row_size(flow)
	if size == 0 { return (0..n).map(_b => List[UInt32]()) }

	places := flow.places.count()
	var blk_kills = List[List[Int]]()
	var blk_gen_slots = List[List[Int]]()
	var blk_gen_nodes = List[List[UInt32]]()
	var stamp = (0..size).map(_i => 0)
	var val = (0..size).map(_i => NO_USE)

	for b in 0..n {
		gen_id := b + 1
		var touched = List[Int]()
		events := flow.blocks[b].events
		var e = events.length()

		while e > 0 {
			e -= 1

			event := events[e]

			if event.kind == FE_DEF or event.kind == FE_SET {
				record_kill_below(
					flow, stamp, val, touched, gen_id.to_int_wrapping(), event.place
				)
				if event.place == flow.places.root(event.place) {
					record_slot(
						stamp, val, touched, gen_id.to_int_wrapping(),
						places + event.place.to_int(), NO_USE
					)
				}
			} else if event.kind == FE_BIND or event.kind == FE_LOOK {
				into := event.into.to_int()
				record_kill_below(
					flow, stamp, val, touched, gen_id.to_int_wrapping(), event.into
				)
				record_slot(
					stamp, val, touched, gen_id.to_int_wrapping(), places + into, NO_USE
				)

				u := use_slot(flow, alias, event.place)
				record_slot(
					stamp, val, touched, gen_id.to_int_wrapping(), u, event.node
				)
			} else if (
				event.kind == FE_READ or event.kind == FE_MOVE
				or event.kind == FE_MUTATE
			) {
				u := use_slot(flow, alias, event.place)
				record_slot(
					stamp, val, touched, gen_id.to_int_wrapping(), u, event.node
				)
			}
		}

		var kills = List[Int]()
		var gen_s = List[Int]()
		var gen_n = List[UInt32]()

		for s in touched {
			if val[s] == NO_USE {
				kills.append(s)
			} else {
				gen_s.append(s)
				gen_n.append(val[s])
			}
		}

		blk_kills.append(kills)
		blk_gen_slots.append(gen_s)
		blk_gen_nodes.append(gen_n)
	}

	var live = (0..n).map(_b => (0..size).map(_l => NO_USE))
	var queued = (0..n).map(_b => false)
	var work = List[Int]()
	var row = (0..size).map(_l => NO_USE)

	// Pass 1 in reverse block order matches the original sweep's witness priority
	// and converges acyclic CFGs in one pass; only back-edge preds (`p >= b0`) enter
	// the worklist.
	var b0 = n

	while b0 > 0 {
		b0 -= 1

		succs := flow.blocks[b0].succs
		gs := blk_gen_slots[b0]
		gn := blk_gen_nodes[b0]

		if succs.is_empty() {
			if gs.is_empty() { continue }

			for k in 0..gs.length().to_int_wrapping() {
				live[b0][gs[k].to_uint64_wrapping()] = gn[k]
			}

			for p in preds[b0] {
				if p >= b0.to_int_wrapping() and not queued[p] {
					queued[p.to_uint64_wrapping()] = true
					work.append(p)
				}
			}

			continue
		}

		if succs.length() == 1 {
			src := live[succs[0]]
			for l in 0..size {
				row[l.to_uint64_wrapping()] = src[l]
			}
		} else {
			for l in 0..size {
				row[l.to_uint64_wrapping()] = NO_USE
			}

			for next in succs {
				src := live[next]
				for l in 0..size {
					if row[l] == NO_USE { row[l.to_uint64_wrapping()] = src[l] }
				}
			}
		}

		for s in blk_kills[b0] {
			row[s.to_uint64_wrapping()] = NO_USE
		}
		for k in 0..gs.length().to_int_wrapping() {
			row[gs[k].to_uint64_wrapping()] = gn[k]
		}

		var any_live = false

		for l in 0..size {
			if row[l] != NO_USE {
				any_live = true
				break
			}
		}

		if any_live {
			for l in 0..size {
				live[b0][l.to_uint64_wrapping()] = row[l]
			}

			for p in preds[b0] {
				if p >= b0.to_int_wrapping() and not queued[p] {
					queued[p.to_uint64_wrapping()] = true
					work.append(p)
				}
			}
		}
	}

	while not work.is_empty() {
		b := work.pop() or 0
		queued[b.to_uint64_wrapping()] = false

		succs := flow.blocks[b].succs
		if succs.is_empty() { continue }

		if succs.length() == 1 {
			src := live[succs[0]]
			for l in 0..size {
				row[l.to_uint64_wrapping()] = src[l]
			}
		} else {
			for l in 0..size {
				row[l.to_uint64_wrapping()] = NO_USE
			}

			for next in succs {
				src := live[next]
				for l in 0..size {
					if row[l] == NO_USE { row[l.to_uint64_wrapping()] = src[l] }
				}
			}
		}

		for s in blk_kills[b] {
			row[s.to_uint64_wrapping()] = NO_USE
		}

		gs := blk_gen_slots[b]
		gn := blk_gen_nodes[b]
		for k in 0..gs.length().to_int_wrapping() {
			row[gs[k].to_uint64_wrapping()] = gn[k]
		}

		var diff = false

		for l in 0..size {
			// Only whether a use exists decides; the witness is whichever came first.
			if (row[l] == NO_USE) != (live[b][l] == NO_USE) {
				diff = true
				break
			}
		}

		if diff {
			for l in 0..size {
				live[b][l.to_uint64_wrapping()] = row[l]
			}

			for p in preds[b] {
				if not queued[p] {
					queued[p.to_uint64_wrapping()] = true
					work.append(p)
				}
			}
		}
	}

	return live
}

// For each block start, whether each place is assigned again on every path before the
// function returns, bit-packed 64 places per word. A field bound and refilled is a
// partial move, not a view.
fn refills(flow &Flow, preds &List[List[Int]]) List[List[Int]] {
	count := flow.places.count()
	n := flow.blocks.length()
	words := (count + 63) / 64
	if words == 0 { return (0..n).map(_b => List[Int]()) }

	var gen = (0..n).map(_b => (0..words).map(_w => 0))

	for b in 0..n {
		for event in flow.blocks[b].events {
			if event.kind == FE_BIND or event.kind == FE_LOOK {
				p := event.into.to_int()
				gen[b][(p / 64).to_uint64_wrapping()] = gen[b][p / 64] | (1 << (p % 64))
			} else if event.kind == FE_SET or event.kind == FE_DEF {
				p := event.place.to_int()
				gen[b][(p / 64).to_uint64_wrapping()] = gen[b][p / 64] | (1 << (p % 64))
			}
		}
	}

	var filled = (0..n).map(
		b => if b.to_int_wrapping() == EXIT_BLOCK {
			(0..words).map(_w => 0)
		} else {
			(0..words).map(_w => -1)
		}
	)
	var queued = (0..n).map(_b => false)
	var work = List[Int]()

	if EXIT_BLOCK < n.to_int_wrapping() {
		for p in preds[EXIT_BLOCK] {
			if p != EXIT_BLOCK and not queued[p] {
				queued[p.to_uint64_wrapping()] = true
				work.append(p)
			}
		}
	}

	var row = (0..words).map(_w => -1)

	while not work.is_empty() {
		b := work.pop() or 0
		queued[b.to_uint64_wrapping()] = false
		if b == EXIT_BLOCK { continue }

		for w in 0..words {
			row[w.to_uint64_wrapping()] = -1
		}

		for next in flow.blocks[b].succs {
			src := filled[next]
			for w in 0..words {
				row[w.to_uint64_wrapping()] = row[w] & src[w]
			}
		}

		var diff = false

		for w in 0..words {
			nv := row[w] | gen[b][w]

			if nv != filled[b][w] {
				filled[b][w.to_uint64_wrapping()] = nv
				diff = true
			}
		}

		if diff {
			for p in preds[b] {
				if p != EXIT_BLOCK and not queued[p] {
					queued[p.to_uint64_wrapping()] = true
					work.append(p)
				}
			}
		}
	}

	return filled
}

// Whether `place` (or a path it is part of) is assigned again on every path after event
// `index` of `block`.
fn refilled_after(
	flow &Flow, filled &List[List[Int]], block, index Int, place UInt32
) Bool {
	events := flow.blocks[block].events
	n := events.length()

	for e in (index + 1)..n.to_int_wrapping() {
		ev := events[e]

		if ev.kind == FE_BIND or ev.kind == FE_LOOK {
			if flow.places.within(ev.into, place) { return true }
		} else if ev.kind == FE_SET or ev.kind == FE_DEF {
			if flow.places.within(ev.place, place) { return true }
		}
	}

	succs := flow.blocks[block].succs
	var at = place

	while at != NO_PLACE {
		idx := at.to_int()
		w := idx / 64
		mask := 1 << (idx % 64)
		var all_set = true

		for next in succs {
			if (filled[next][w] & mask) == 0 {
				all_set = false
				break
			}
		}

		if all_set { return true }

		at = flow.places.parent[idx]
	}

	return false
}

// Follows aliases to the owner.
export fn owner_of(alias &List[UInt32], local UInt32) UInt32 {
	var at = local
	while alias[at.to_int()] != at {
		at = alias[at.to_int()]
	}
	return at
}

// Whether the value at `place`, as event `index` of `block` leaves it, is used again
// before the place is assigned: on some path the path itself or one below it is used
// first. A use of the whole record in between (a call with the record as its receiver)
// does not count: the field is refilled before anything depends on it.
fn used_before_set(flow &Flow, block, index Int, place UInt32) Bool {
	var seen = flow.blocks.map(b => false)
	var work = [block]
	var from = [index + 1]

	while not work.is_empty() {
		at := work.pop() or 0
		var e = from.pop() or 0
		var closed = false
		events := flow.blocks[at].events

		while e < events.length().to_int_wrapping() and not closed {
			event := events[e]
			e += 1

			if event.kind == FE_SET or event.kind == FE_DEF {
				if flow.places.within(event.place, place) { closed = true }
			} else if (
				(event.kind == FE_BIND or event.kind == FE_LOOK)
				and flow.places.within(event.into, place)
				and not flow.places.within(place, event.place)
			) {
				closed = true
			} else if (
				(
					event.kind == FE_READ or event.kind == FE_MOVE
					or event.kind == FE_MUTATE or event.kind == FE_BIND
					or event.kind == FE_LOOK
				)
				and flow.places.within(place, event.place)
			) {
				return true
			}
		}

		if closed { continue }

		for next in flow.blocks[at].succs {
			if not seen[next] {
				seen[next.to_uint64_wrapping()] = true
				work.append(next)
				from.append(0)
			}
		}
	}

	return false
}

// Which locals view which owner. A binding views its source unless it is a `var`
// taking the source at the source's last use; a name bound to different owners on
// different paths owns its value.
fn resolve_views(flow &Flow, preds &List[List[Int]]) Facts {
	locals := flow.places.locals
	var alias = (0..locals).map(l => l.to_uint32() or 0)
	var taken = Map[UInt32, Bool]()
	var conflict = (0..locals).map(_l => false)
	var bound = (0..locals).map(_l => NO_USE)
	var source = (0..locals).map(_l => NO_PLACE)
	var soft = (0..locals).map(_l => true)
	var moved_local = (0..locals).map(_l => false)
	var has_bind = false

	for b in 0..flow.blocks.length().to_int_wrapping() {
		for ev in flow.blocks[b].events {
			if ev.kind == FE_MOVE and ev.place.to_int() < locals {
				moved_local[ev.place.to_int().to_uint64_wrapping()] = true
			} else if ev.kind == FE_BIND {
				has_bind = true
			}
		}
	}

	// Pass 1: every binding that is not a `var` (or a compiler temporary that is
	// subsequently moved) is a view. Skipping moved compiler temporaries here
	// prevents their own uses from poisoning liveness of their source in Pass 2.
	for block in flow.blocks {
		for event in block.events {
			if event.kind != FE_BIND and event.kind != FE_LOOK { continue }

			into_i := event.into.to_int()
			src_root := flow.places.root(event.place)
			if (
				event.kind == FE_BIND
				and (
					flow.mutable[into_i]
					or (flow.temps[into_i] and moved_local[into_i])
					or (
						(
							(
								flow.match_binds[into_i] and event.place == src_root
							)
							or (
								event.place != src_root
								and into_i < flow.has_close.length().to_int_wrapping()
								and flow.has_close[into_i]
							)
						)
						and flow.temps[src_root.to_int()]
						and alias[src_root.to_int()] == src_root
					)
				)
			) {
				continue
			}

			owner := owner_of(alias, src_root)
			into := into_i
			from := src_root.to_int()
			if (
				(event.kind != FE_BIND and not flow.whole_looks.contains(event.into))
				or flow.item_after[into] >= 0 or event.place != from.to_uint32()
				or (alias[from] != from.to_uint32() and not soft[from])
			) {
				soft[into.to_uint64_wrapping()] = false
			}

			if conflict[into] or (alias[into] != event.into and alias[into] != owner) {
				alias[into.to_uint64_wrapping()] = event.into
				conflict[into.to_uint64_wrapping()] = true
			} else if owner != event.into {
				alias[into.to_uint64_wrapping()] = owner
				bound[into.to_uint64_wrapping()] = event.node
				source[into.to_uint64_wrapping()] = event.place
			}
		}
	}

	var reusable_live = List[List[UInt32]]()

	if has_bind {
		// Pass 2: a binding takes its source when nothing reads the source later. A
		// `var` takes a whole value or a field at its last use; any binding takes a
		// field that is assigned again before it is used (`d := r.door`, then
		// `r.door = ..`).
		pre_self := (0..locals).map(l => alias[l].to_int() == l)
		first := liveness(flow, alias, preds)
		filled := refills(flow, preds)

		for b in 0..flow.blocks.length().to_int_wrapping() {
			for i in 0..flow.blocks[b].events.length().to_int_wrapping() {
				event := flow.blocks[b].events[i]
				if event.kind != FE_BIND { continue }

				into := event.into.to_int()
				mutable := flow.mutable[into]
				src_root := flow.places.root(event.place)
				owner := owner_of(alias, src_root)
				whole := event.place == owner
				refilled := refilled_after(flow, filled, b, i, event.place)
				after := flow.item_after[into]
				can_take := (
					alias[owner.to_int()] == owner
					and (
						src_root == owner or soft[src_root.to_int()]
					)
					and (
						not flow.kept[owner.to_int()] or (refilled and not whole)
					)
					and (
						if mutable {
							whole or not flow.parts_kept[owner.to_int()] or refilled
						} else {
							(
								refilled
								or (
									after >= 0 and whole
								)
								or (
									flow.temps[owner.to_int()]
									and (whole or not flow.parts_kept[owner.to_int()])
								)
								or (
									flow.match_binds[into]
									and not flow.parts_kept[owner.to_int()]
								)
								or (
									flow.temps[into] and moved_local[into]
									and (whole or not flow.parts_kept[owner.to_int()])
								)
								or (
									into < flow.has_close.length().to_int_wrapping()
									and flow.has_close[into]
									and (whole or not flow.parts_kept[owner.to_int()])
								)
							)
						}
					)
				)
				checked_place := if event.place == src_root {
					owner
				} else {
					event.place
				}
				free := if not can_take {
					false
				} else if refilled {
					not used_before_set(flow, b, i, event.place)
				} else {
					next_use(flow, alias, first, b, i, checked_place) == NO_USE
				}

				if can_take and free {
					taken[event.node] = true
					alias[into.to_uint64_wrapping()] = event.into
				} else if (
					(
						(
							mutable
							and not flow.kept[
								owner.to_int()
							]
							and not (
								event.place != owner and flow.parts_kept[owner.to_int()]
							)
						)
						or (
							flow.temps[into] and moved_local[into]
						)
					)
					and owner != event.into
				) {
					alias[into.to_uint64_wrapping()] = owner
					bound[into.to_uint64_wrapping()] = event.node
					source[into.to_uint64_wrapping()] = event.place
				}
			}
		}

		// Alias chains settle on the final owner.
		for l in 0..locals {
			alias[l.to_uint64_wrapping()] = owner_of(alias, l.to_uint32() or 0)
		}

		// `use_slot` only distinguishes `alias[l] == l` vs `alias[l] != l`, so `first`
		// remains valid as `Facts.live_in` whenever no local changed self-ownership.
		var self_changed = false

		for l in 0..locals {
			if (alias[l].to_int() == l) != pre_self[l] {
				self_changed = true
				break
			}
		}

		if not self_changed { reusable_live = first }
	} else {
		// Alias chains settle on the final owner.
		for l in 0..locals {
			alias[l.to_uint64_wrapping()] = owner_of(alias, l.to_uint32() or 0)
		}
	}

	return Facts(
		alias, taken, bound, source, soft, List[List[UInt8]](), List[Bool](),
		reusable_live
	)
}

export fn analyze(flow &Flow) Facts {
	preds := build_preds(flow)
	var views = resolve_views(flow, preds)
	count := flow.places.count()
	var entry = flow.blocks.map(_b => List[UInt8]())
	var reachable = flow.blocks.map(_b => false)
	entry[0] = (0..count).map(_p => ST_UNINIT)
	reachable[0] = true

	// A block waits in the list once however many of its predecessors changed.
	var work = [0]
	var queued = flow.blocks.map(_b => false)
	queued[0] = true

	while not work.is_empty() {
		block := work.pop() or 0
		queued[block.to_uint64_wrapping()] = false

		var state = entry[block].clone()
		for event in flow.blocks[block].events {
			step(flow, views.taken, views.alias, views.soft, state, event)
		}

		succs := flow.blocks[block].succs

		if succs.length() == 1 and not reachable[succs[0]] {
			next := succs[0]
			reachable[next.to_uint64_wrapping()] = true
			entry[next.to_uint64_wrapping()] = state

			if not queued[next] {
				queued[next.to_uint64_wrapping()] = true
				work.append(next)
			}

			continue
		}

		for next in succs {
			if not reachable[next] {
				reachable[next.to_uint64_wrapping()] = true
				entry[next.to_uint64_wrapping()] = state.clone()

				if not queued[next] {
					queued[next.to_uint64_wrapping()] = true
					work.append(next)
				}

				continue
			}

			var changed = false

			for p in 0..count {
				joined := join_state(entry[next][p], state[p])

				if joined != entry[next][p] {
					entry[next][p.to_uint64_wrapping()] = joined
					changed = true
				}
			}

			if changed and not queued[next] {
				queued[next.to_uint64_wrapping()] = true
				work.append(next)
			}
		}
	}

	var facts = views
	facts.entry = entry
	facts.reachable = reachable
	if facts.live_in.is_empty() {
		facts.live_in = liveness(flow, facts.alias, preds)
	}

	for k in flow.extra_looks.keys() {
		var owners = List[UInt32]()

		for p in flow.extra_looks[k] {
			o := owner_of(facts.alias, flow.places.root(p))
			if not owners.contains(o) {
				owners.append(o)
			}
		}

		if not owners.is_empty() { facts.extra_aliases[k] = owners }
	}

	return facts
}
