// `s = s + piece` and `s += piece` grow `s` in place. The source builds the new string from
// a load of `s`, then drops the old `s` before storing the new one; when nothing else
// looks at `s` in between, the old string dies right here, so the concatenation takes
// it and the runtime reuses its block (a logarithmic number of reallocations over a
// loop) instead of copying it every time. A join whose first part is such an `s` grows
// it the same way (design/wiki/compiler/a-dying-string-grows-in-place.md).
import (
	count_inst_uses from "./ops.ms",
	successors from "./unwind.ms",
	MIR_NONE,
	MIR_TY_STRING,
	MOP_DROP,
	MOP_FIELD_SET,
	MOP_LIST_APPEND,
	MOP_LIST_CLEAR,
	MOP_LIST_EXTEND,
	MOP_LIST_POP,
	MOP_LIST_SET,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MAP_CLEAR,
	MOP_MAP_SET,
	MOP_STR_APPEND,
	MOP_STR_CONCAT,
	MOP_STR_JOIN,
	MOP_STR_JOIN_GROW,
	MirFunc from "@mir/mir.ms",
)

// Whether `op` names a local in `a`.
fn names_local(op UInt8) Bool {
	return (
		op == MOP_LOCAL_LOAD or op == MOP_LOCAL_STORE or op == MOP_LOCAL_ADDR
		or op == MOP_DROP or op == MOP_FIELD_SET or op == MOP_LIST_APPEND
		or op == MOP_LIST_SET or op == MOP_LIST_CLEAR or op == MOP_LIST_POP
		or op == MOP_LIST_EXTEND or op == MOP_MAP_SET or op == MOP_MAP_CLEAR
	)
}

// The first operand of the concatenation or join `id`, or MIR_NONE.
fn first_part(f &MirFunc, id UInt32) UInt32 {
	i := id.to_int()
	if f.ops[i] == MOP_STR_CONCAT { return f.a[i] }
	if f.ops[i] == MOP_STR_JOIN and f.extra[f.b[i].to_int()] > 0 {
		return f.extra[f.b[i].to_int() + 1]
	}

	return MIR_NONE
}

// The position in `insts` of the drop of local `l` that follows position `from`, with
// nothing between that names `l`, or -1.
fn drop_after(f &MirFunc, insts &List[UInt32], from, l Int) Int {
	for k in (from + 1)..insts.length().to_int_wrapping() {
		i := insts[k].to_int()
		if not names_local(f.ops[i]) or f.a[i].to_int() != l { continue }
		if f.ops[i] == MOP_DROP and f.b[i] == MIR_NONE { return k }

		return -1
	}

	return -1
}

// Whether anything in block `b` from position `from` up to `to` names local `l`.
fn block_names(f &MirFunc, b, from, to, l Int) Bool {
	insts := f.blocks[b].insts

	for k in from..to {
		i := insts[k].to_int()
		if names_local(f.ops[i]) and f.a[i].to_int() == l { return true }
	}

	return false
}

// The blocks that can be reached from `start` by going on, marked.
fn reach(f &MirFunc, edges &List[List[Int]], start Int) List[Bool] {
	var seen = f.blocks.map(b => false)
	var work = [start]

	while not work.is_empty() {
		at := work.pop() or start

		for next in edges[at] {
			if not seen[next] {
				seen[next.to_uint64_wrapping()] = true
				work.append(next)
			}
		}
	}

	return seen
}

// Whether no instruction on any path from position `pv` of block `bv` to the join at
// position `p` of block `bj` names local `l`: the instructions after the load in its
// block, the ones before the join in its own, and every block between them. (Where
// both are one block, only what lies between the two.)
fn untouched_between(
	f &MirFunc, fwd, back &List[List[Int]], bv, pv, bj, p, l Int
) Bool {
	if bv == bj { return not block_names(f, bv, pv + 1, p, l) }
	if block_names(f, bv, pv + 1, f.blocks[bv].insts.length().to_int_wrapping(), l) {
		return false
	}
	if block_names(f, bj, 0, p, l) { return false }

	from_load := reach(f, fwd, bv)
	to_join := reach(f, back, bj)

	for x in 0..f.blocks.length().to_int_wrapping() {
		if x == bv or x == bj or not from_load[x] or not to_join[x] { continue }
		if block_names(f, x, 0, f.blocks[x].insts.length().to_int_wrapping(), l) {
			return false
		}
	}

	return true
}

// Lets every concatenation and join of `f` that is the last use of its first string
// take it. Answers whether it changed anything.
export fn grow_strings(var f &MirFunc) Bool {
	var has_str = false

	for op in f.ops {
		if op == MOP_STR_CONCAT or op == MOP_STR_JOIN {
			has_str = true
			break
		}
	}

	if not has_str { return false }

	var uses = f.ops.map(o => 0)
	var block_of = f.ops.map(o => 0)
	var pos_of = f.ops.map(o => 0)
	var fwd = List[List[Int]]()
	var back = f.blocks.map(b => List[Int]())

	for b in 0..f.blocks.length().to_int_wrapping() {
		fwd.append(successors(f, b))
		for next in fwd[b] {
			back[next].append(b)
		}
	}

	for b in 0..f.blocks.length().to_int_wrapping() {
		blk := f.blocks[b]

		for k in 0..blk.insts.length().to_int_wrapping() {
			id := blk.insts[k]
			block_of[id.to_int().to_uint64_wrapping()] = b
			pos_of[id.to_int().to_uint64_wrapping()] = k
			count_inst_uses(f, id, uses)
		}

		count_inst_uses(f, blk.term, uses)
	}

	var changed = false

	for b in 0..f.blocks.length().to_int_wrapping() {
		insts := f.blocks[b].insts.clone()
		var gone = List[Int]()

		for p in 0..insts.length().to_int_wrapping() {
			id := insts[p]
			i := id.to_int()
			if f.ops[i] != MOP_STR_CONCAT and f.ops[i] != MOP_STR_JOIN { continue }

			v := first_part(f, id)
			if v == MIR_NONE or f.ops[v.to_int()] != MOP_LOCAL_LOAD { continue }
			if uses[v.to_int()] != 1 or f.tys[v.to_int()] != MIR_TY_STRING {
				continue
			}

			l := f.a[v.to_int()].to_int()

			// A local that points elsewhere is the caller's own string when it is a
			// `var` parameter, and no one else can reach it during the call; any other
			// pointer-backed local may name part of a larger value.
			if (
				l >= f.param_count.to_int()
				and l < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[l]
			) {
				continue
			}

			// The old string is dropped right after the join, and nothing that runs
			// from the load to the join names the local.
			d := drop_after(f, insts, p, l)
			if d < 0 { continue }
			if not untouched_between(
				f, fwd, back, block_of[v.to_int()], pos_of[v.to_int()], b, p, l
			) {
				continue
			}

			f.ops[i.to_uint64_wrapping()] = (
				if f.ops[
					i
				] == MOP_STR_CONCAT { MOP_STR_APPEND } else { MOP_STR_JOIN_GROW }
			)
			gone.append(d)
			changed = true
		}

		if not gone.is_empty() {
			kept := (0..insts.length().to_int_wrapping()).filter(
				k => not gone.contains(k)
			).map(k => insts[k])
			f.blocks[b].insts = kept
		}
	}

	return changed
}
