// How long a value that lives in memory is read. A backend that keeps a record or an
// enum in a stack slot can give a slot back once the last read of the value, and of
// every view into it, is behind it; two values that are never read at the same time
// then share one slot. `read_ends` finds the last read of each value inside its own
// block.
import (
	MIR_NONE,
	MOP_CALL,
	MOP_ENUM_FIELD,
	MOP_ENUM_TAG,
	MOP_FIELD_GET,
	MOP_IFACE_CALL,
	MOP_INDIRECT_CALL,
	MOP_IS_NOT_NULL,
	MOP_LOCAL_STORE,
	MOP_NULLABLE_UNWRAP,
	MOP_RES_IS_OK,
	MOP_RES_UNWRAP_ERR,
	MOP_RES_UNWRAP_OK,
	MirFunc,
	is_register_ty from "./mir.ms",
	operands_of from "./operands.ms",
)

// An operation that reads a part of its operand and, for a part that is itself a record
// or an enum, yields a view into the operand's memory rather than a copy.
fn is_view_op(op UInt8) Bool {
	return (
		op == MOP_FIELD_GET or op == MOP_ENUM_FIELD or op == MOP_RES_UNWRAP_OK
		or op == MOP_RES_UNWRAP_ERR or op == MOP_NULLABLE_UNWRAP
	)
}

// An operation that only reads the value it is given and keeps nothing of it.
fn is_reading_op(op UInt8) Bool {
	return op == MOP_ENUM_TAG or op == MOP_RES_IS_OK or op == MOP_IS_NOT_NULL
}

fn is_call_op(op UInt8) Bool {
	return op == MOP_CALL or op == MOP_INDIRECT_CALL or op == MOP_IFACE_CALL
}

// For each instruction, the position in its block after which neither its value nor a
// view of it is read, or -1 when it may be read later or elsewhere (by a terminator,
// another block, or an operation that keeps the memory it is given).
export fn read_ends(f &MirFunc) List[Int] {
	n := f.ops.length()
	var ends = [-1].repeated(n)
	if n == 0 { return ends }

	var users = f.ops.map(o => List[UInt32]())
	var block_of = [-1].repeated(n)
	var pos_of = [0].repeated(n)

	for b in 0..f.blocks.length().to_int_wrapping() {
		blk := f.blocks[b]

		for k in 0..blk.insts.length().to_int_wrapping() {
			id := blk.insts[k]
			block_of[id.to_int().to_uint64_wrapping()] = b
			pos_of[id.to_int().to_uint64_wrapping()] = k
			for v in operands_of(f, id) {
				if v != MIR_NONE and v.to_int() < n.to_int_wrapping() {
					users[v.to_int()].append(id)
				}
			}
		}

		if blk.term != MIR_NONE {
			// A terminator's operands are read after the block's last instruction.
			for v in operands_of(f, blk.term) {
				if v != MIR_NONE and v.to_int() < n.to_int_wrapping() {
					users[v.to_int()].append(blk.term)
				}
			}
		}
	}

	// -2: not worked out yet.
	var memo = [-2].repeated(n)

	for i in 0..n {
		if block_of[i] < 0 or is_register_ty(f.tys[i]) { continue }

		ends[i] = last_read(f, users, block_of, pos_of, memo, i.to_int_wrapping())
	}

	return ends
}

// The position of the last read of instruction `v`'s value and of the views of it, or
// -1.
fn last_read(
	f &MirFunc, users &List[List[UInt32]], block_of, pos_of &List[Int],
	var memo &List[Int], v Int
) Int {
	if memo[v] != -2 { return memo[v] }

	// A value is not a view of itself, so a cycle cannot be met; the guard keeps a
	// malformed function from looping.
	memo[v.to_uint64_wrapping()] = -1

	got := last_read_of(f, users, block_of, pos_of, memo, v)
	memo[v.to_uint64_wrapping()] = got
	return got
}

fn last_read_of(
	f &MirFunc, users &List[List[UInt32]], block_of, pos_of &List[Int],
	var memo &List[Int], v Int
) Int {
	b := block_of[v]
	var last = pos_of[v]

	for u in users[v] {
		ui := u.to_int()
		if block_of[ui] != b { return -1 }

		op := f.ops[ui]
		if pos_of[ui] > last { last = pos_of[ui] }
		if is_reading_op(op) { continue }

		if op == MOP_LOCAL_STORE {
			// A copy into a local, unless the local points at the memory it is given.
			lid := f.a[ui].to_int()
			if f.b[ui].to_int() != v { return -1 }
			if lid < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[lid] {
				return -1
			}

			continue
		}

		if is_view_op(op) {
			if f.a[ui].to_int() != v { return -1 }
			if is_register_ty(f.tys[ui]) { continue }
		} else if is_call_op(op) {
			// An argument is read during the call; a result that is a record may point
			// into it.
			if is_register_ty(f.tys[ui]) { continue }
		} else {
			return -1
		}

		inner := last_read(f, users, block_of, pos_of, memo, ui)
		if inner < 0 { return -1 }

		if inner > last { last = inner }
	}

	return last
}
