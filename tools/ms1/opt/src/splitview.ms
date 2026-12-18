// A split whose list the function only reads in place needs no heap list: its pieces go
// to a buffer in the frame. The runtime does that for the same text
// (`msrt_string_split_view_into`); this pass picks it where the list never leaves the
// function (design/wiki/compiler/a-read-only-split-needs-no-heap-list.md).
import (
	MIR_NONE, MOP_DROP, MOP_FIELD_SET, MOP_LIST_APPEND, MOP_LIST_CLEAR, MOP_LIST_EXTEND,
	MOP_LIST_GET, MOP_LIST_LEN, MOP_LIST_POP, MOP_LIST_SET, MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD, MOP_LOCAL_STORE, MOP_MAP_CLEAR, MOP_MAP_SET, MOP_SCONST,
	MOP_STR_SPLIT, MOP_STR_SPLIT_FRAME, MirFunc from "@mir/mir.ms",
	operands_of from "@mir/operands.ms",
)

// How the values and locals of a function are used.
type SplitUses {
	// Per value: reads of it as a list (its length or an element), the element-0 read
	// when there is one, and every other use.
	reads List[Int]
	others List[Int]
	// Per value: the local it is stored into, and how many stores take it.
	stored_to List[Int]
	stored List[Int]
	// Per local: the stores into it, the loads from it, whether an op that can change
	// it or let it escape names it, and whether it is dropped in this function.
	stores List[Int]
	loads List[List[UInt32]]
	pinned List[Bool]
	dropped List[Bool]
}

// Whether `op` names its local in `a` and may change it or let it escape.
fn names_local_unsafely(op UInt8) Bool {
	return (
		op == MOP_LOCAL_ADDR or op == MOP_FIELD_SET or op == MOP_LIST_APPEND
		or op == MOP_LIST_SET or op == MOP_LIST_CLEAR or op == MOP_LIST_POP
		or op == MOP_LIST_EXTEND or op == MOP_MAP_SET or op == MOP_MAP_CLEAR
	)
}

fn count_uses(f &MirFunc) SplitUses {
	var u = SplitUses(
		reads: f.ops.map(o => 0), others: f.ops.map(o => 0),
		stored_to: f.ops.map(o => -1), stored: f.ops.map(o => 0),
		stores: f.local_types.map(t => 0),
		loads: f.local_types.map(t => List[UInt32]()),
		pinned: f.local_types.map(t => false), dropped: f.local_types.map(t => false)
	)

	for blk in f.blocks {
		for id in blk.insts {
			i := id.to_int()
			op := f.ops[i]

			if op == MOP_DROP {
				l := f.a[i].to_int()
				if l < u.dropped.length().to_int_wrapping() {
					u.dropped[l.to_uint64_wrapping()] = true
				}
				continue
			}

			if op == MOP_LOCAL_LOAD {
				u.loads[f.a[i].to_int()].append(id)
				continue
			}

			if op == MOP_LOCAL_STORE {
				l := f.a[i].to_int()
				l_at := l.to_uint64_wrapping()
				u.stores[l_at] += 1

				// A load of a local stored on is an alias of it: the list escapes.
				if f.b[i] != MIR_NONE and f.ops[f.b[i].to_int()] == MOP_LOCAL_LOAD {
					u.others[f.b[i].to_int().to_uint64_wrapping()] = (
						u.others[f.b[i].to_int()] + 1
					)
				}

				if f.b[i] != MIR_NONE {
					u.stored[f.b[i].to_int().to_uint64_wrapping()] = (
						u.stored[f.b[i].to_int()] + 1
					)
					u.stored_to[f.b[i].to_int().to_uint64_wrapping()] = l
				}

				continue
			}

			// `a` names a local here, or a value that points at one: either way the index is
			// only a guess at the local, which makes pinning it the safe reading.
			if (
				names_local_unsafely(op)
				and f.a[i].to_int() < u.pinned.length().to_int_wrapping()
			) {
				u.pinned[f.a[i].to_int().to_uint64_wrapping()] = true
			}

			is_read := op == MOP_LIST_LEN or op == MOP_LIST_GET
			var at = 0

			for x in operands_of(f, id) {
				if x == MIR_NONE { continue }

				xi := x.to_int()
				if xi >= u.reads.length().to_int_wrapping() { continue }

				if is_read and at == 0 {
					xi_at := xi.to_uint64_wrapping()
					u.reads[xi_at] += 1
				} else {
					xi_at := xi.to_uint64_wrapping()
					u.others[xi_at] += 1
				}

				at += 1
			}
		}

		for x in operands_of(f, blk.term) {
			if x != MIR_NONE {
				u.others[x.to_int().to_uint64_wrapping()] = u.others[x.to_int()] + 1
			}
		}
	}

	return u
}

// Whether local `l` holds only the list `v`, and everything that loads it only reads
// it.
fn local_only_read(f &MirFunc, u &SplitUses, l Int, v UInt32) Bool {
	if u.pinned[l] or u.stores[l] != 1 or u.stored[v.to_int()] != 1 { return false }
	if l < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[l] {
		return false
	}

	return u.loads[l].all(ld => u.others[ld.to_int()] == 0)
}

// Whether the source string `src` stays alive and unmodified for the entire function,
// so zero-copy view pieces returned by `msrt_string_split_view_into` cannot dangle.
fn source_outlives_split(f &MirFunc, u &SplitUses, src UInt32) Bool {
	if src == MIR_NONE { return false }

	si := src.to_int()
	if si >= f.ops.length().to_int_wrapping() { return false }

	op := f.ops[si]
	if op == MOP_SCONST { return true }
	if op != MOP_LOCAL_LOAD { return false }

	l := f.a[si].to_int()
	if l >= u.pinned.length().to_int_wrapping() { return false }

	return not u.pinned[l] and u.stores[l] == 0 and not u.dropped[l]
}

// Gives each split of `f` the form its uses allow: the pieces in the frame when the
// list is only read, the first piece alone when that is all that is read. Answers
// whether it changed anything; the list values left unused are for the dead-code sweep.
export fn view_splits(var f &MirFunc) Bool {
	var has_split = false

	for op in f.ops {
		if op == MOP_STR_SPLIT {
			has_split = true
			break
		}
	}

	if not has_split { return false }

	u := count_uses(f)
	var changed = false

	for bi in 0..f.blocks.length().to_int_wrapping() {
		for at in 0..f.blocks[bi].insts.length().to_int_wrapping() {
			id := f.blocks[bi].insts[at]
			i := id.to_int()
			if f.ops[i] != MOP_STR_SPLIT or u.others[i] != 0 { continue }
			if not source_outlives_split(f, u, f.a[i]) { continue }

			// The list itself is only read: the first piece alone, or the frame buffer.
			if u.stored[i] == 0 {
				if u.reads[i] > 0 {
					f.ops[i.to_uint64_wrapping()] = MOP_STR_SPLIT_FRAME
					changed = true
				}

				continue
			}

			// Stored once, to a local that is only read.
			if u.stored[i] == 1 and local_only_read(f, u, u.stored_to[i], id) {
				f.ops[i.to_uint64_wrapping()] = MOP_STR_SPLIT_FRAME
				changed = true
			}
		}
	}

	return changed
}
