// Drops for the self-hosted compiler (design/proposals/self-host-drops.md). Lowering
// keeps the owners it creates and the owned temporaries of the statement it is in:
//
// - an owner is a local bound to a fresh owned value; a runtime flag says whether it
//   still holds the value, and each scope exit frees the owners it leaves;
// - a temporary is a fresh owned value that nothing keeps: if every use of it is a
//   borrow, it is freed at the end of its statement; any other use hands it on, and
//   anything unsure leaks instead of freeing early.
import (
	MIR_NONE,
	MIR_TY_STRING,
	MOP_CALL,
	MOP_FLOAT_TO_STR,
	MOP_INT_TO_STR,
	MOP_LIST_JOIN,
	MOP_LOCAL_LOAD,
	MOP_PRINT_STR,
	MOP_STR_CLONE,
	MOP_STR_CONCAT,
	MOP_STR_CONTAINS,
	MOP_STR_ENDS_WITH,
	MOP_STR_EQ,
	MOP_STR_INDEX_OF,
	MOP_STR_IS_EMPTY,
	MOP_STR_LAST_INDEX_OF,
	MOP_STR_LEN,
	MOP_STR_LINES,
	MOP_STR_LOWER,
	MOP_STR_PARSE_INT,
	MOP_STR_REPEAT,
	MOP_STR_REPLACE,
	MOP_STR_SCALAR_AT,
	MOP_STR_SCALAR_LEN,
	MOP_STR_SLICE,
	MOP_STR_SPLIT,
	MOP_STR_STARTS_WITH,
	MirFunc from "./mir.ms",
	operands_of from "./operands.ms",
	HirModule from "@hir/hir.ms",
)

export type Owner {
	local, flag UInt32
}

export type Drops {
	enabled Bool
	// The HIR nodes the ownership pass says hand an owner's value on.
	moves Map[UInt32, Bool] = Map[UInt32, Bool]()
	temps List[UInt32] = []
	temp_blocks List[UInt32] = []
	scopes List[List[Owner]] = []
	flags Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	// The scope depth at each enclosing loop's body.
	loop_depths List[Int] = []
	// Where the temporaries of each statement being lowered begin.
	bases List[Int] = []
	noted Map[UInt32, Bool] = Map[UInt32, Bool]()
	// Each drop of an owner at a scope end: the owner's local and the load it frees.
	drop_locals List[UInt32] = []
	drop_loads List[UInt32] = []
}

// The types whose values this slice frees.
export fn owns_ty(ty UInt32) Bool => ty == MIR_TY_STRING

fn Drops.is_move(node UInt32) Bool => self.enabled and self.moves.contains(node)

// A fresh owned value of an owned type, judged by the instruction that made it.
export fn makes_owned(hir HirModule, f MirFunc, val UInt32) Bool {
	if val == MIR_NONE or not owns_ty(f.tys[val.to_int()]) { return false }

	op := f.ops[val.to_int()]

	if op == MOP_CALL {
		callee := hir.funcs[f.a[val.to_int()].to_int()]
		return not callee.is_extern and not callee.ret_borrow
	}

	return (
		op == MOP_STR_CONCAT
		or op == MOP_STR_CLONE
		or op == MOP_STR_SLICE
		or op == MOP_STR_REPLACE
		or op == MOP_STR_REPEAT
		or op == MOP_STR_LOWER
		or op == MOP_INT_TO_STR
		or op == MOP_FLOAT_TO_STR
		or op == MOP_LIST_JOIN
	)
}

// Whether instruction `id` only reads `val`. A call reads an argument its callee
// borrows; an external call, a store, a return or anything unlisted keeps the value.
fn reads_only(hir HirModule, f MirFunc, id, val UInt32) Bool {
	i := id.to_int()
	op := f.ops[i]

	if op == MOP_CALL {
		callee := hir.funcs[f.a[i].to_int()]
		if callee.is_extern { return false }

		ex := f.b[i].to_int()
		argc := f.extra[ex].to_int()

		for k in 0..argc {
			if f.extra[ex + 1 + k] != val { continue }

			modes := callee.param_modes
			mode := if k < modes.length() { modes[k] } else { 0 }
			if mode != 0 { return false }
		}

		return true
	}

	return (
		op == MOP_STR_LEN
		or op == MOP_STR_IS_EMPTY
		or op == MOP_STR_EQ
		or op == MOP_STR_CONTAINS
		or op == MOP_STR_STARTS_WITH
		or op == MOP_STR_ENDS_WITH
		or op == MOP_STR_CONCAT
		or op == MOP_STR_SLICE
		or op == MOP_STR_INDEX_OF
		or op == MOP_STR_LAST_INDEX_OF
		or op == MOP_STR_SPLIT
		or op == MOP_STR_LINES
		or op == MOP_STR_LOWER
		or op == MOP_STR_REPEAT
		or op == MOP_STR_REPLACE
		or op == MOP_STR_PARSE_INT
		or op == MOP_STR_SCALAR_LEN
		or op == MOP_STR_SCALAR_AT
		or op == MOP_PRINT_STR
	)
}

// Notes `val` as an owned temporary when it is a fresh owned value.
fn var Drops.note(hir HirModule, f MirFunc, cur, val UInt32) Void {
	if not self.enabled or self.noted.contains(val) or not makes_owned(hir, f, val) { return }

	self.noted[val] = true
	self.temps.append(val)
	self.temp_blocks.append(cur)
}

// A load that hands an owner's value on is an owned temporary.
fn var Drops.note_moved(cur, local, val UInt32) Void {
	if not self.enabled or not self.flags.contains(
		local
	) { return }

	self.noted[val] = true
	self.temps.append(val)
	self.temp_blocks.append(cur)
}

fn var Drops.begin() Void {
	if self.enabled { self.bases.append(self.temps.length()) }
}

// Takes `val` out of the temporaries: something keeps it now. True when it was one.
fn var Drops.take(val UInt32) Bool {
	for i in 0..self.temps.length() {
		if self.temps[i] == val {
			self.temps.remove(i)
			self.temp_blocks.remove(i)
			return true
		}
	}

	return false
}

// Ends a statement: the temporaries from its base on that it only read are to be freed
// (most recent first); all of them are forgotten. A temporary made in another block
// than the current one, or kept by any use, is left alone.
fn var Drops.finish(hir HirModule, f MirFunc, cur UInt32) List[UInt32] {
	var out List[UInt32] = []
	if not self.enabled { return out }

	base := self.bases.pop() or 0

	while self.temps.length() > base {
		val := self.temps.pop() or MIR_NONE
		blk := self.temp_blocks.pop() or 0
		if blk != cur or f.is_terminated(cur) { continue }

		if only_read(hir, f, val) { out.append(val) }
	}

	return out
}

// The temporaries of the current statement to free before a return, which leaves the
// rest of the function; they stay listed for the code that is still reachable.
fn Drops.pending(hir HirModule, f MirFunc, cur UInt32) List[UInt32] {
	var out List[UInt32] = []
	if not self.enabled or f.is_terminated(
		cur
	) or self.bases.is_empty() { return out }

	base := self.bases[self.bases.length() - 1]
	var i = self.temps.length()

	while i > base {
		i -= 1
		if self.temp_blocks[i] != cur { continue }

		val := self.temps[i]
		if only_read(hir, f, val) { out.append(val) }
	}

	return out
}

fn only_read(hir HirModule, f MirFunc, val UInt32) Bool {
	for id in val.to_int() + 1..f.ops.length() {
		uses := operands_of(f, id.to_uint32() or 0)
		if uses.contains(val) and not reads_only(hir, f, id.to_uint32() or 0, val) {
			return false
		}
	}

	return true
}

fn var Drops.enter() Void {
	if self.enabled { self.scopes.append([]) }
}

// The owners of the scopes from depth `from` on, innermost first.
fn Drops.owners_from(from Int) List[Owner] {
	var out List[Owner] = []
	var si = self.scopes.length()

	while si > from {
		si -= 1

		var oi = self.scopes[si].length()

		while oi > 0 {
			oi -= 1
			out.append(Owner(self.scopes[si][oi].local, self.scopes[si][oi].flag))
		}
	}

	return out
}

// The owner drops to cancel. An owner whose value some instruction keeps without
// having released its flag (a store, a wrapped result, anything unlisted) may live on
// elsewhere, so none of its scope-end drops run: it leaks rather than freeing early.
fn Drops.seal(hir HirModule, f MirFunc) List[UInt32] {
	var out List[UInt32] = []
	if self.drop_locals.is_empty() { return out }

	var own_loads = Map[UInt32, Bool]()
	for v in self.drop_loads {
		own_loads[v] = true
	}

	var kept = Map[UInt32, Bool]()

	for id in 0..f.ops.length() {
		local := f.a[id]
		if f.ops[id] != MOP_LOCAL_LOAD or not self.flags.contains(
			local
		) { continue }

		uid := id.to_uint32() or 0
		if own_loads.contains(
			uid
		) or self.noted.contains(uid) { continue }

		if not only_read(hir, f, uid) { kept[local] = true }
	}

	for i in 0..self.drop_locals.length() {
		if kept.contains(self.drop_locals[i]) {
			out.append(self.drop_loads[i] + 2)
		}
	}
	return out
}

fn Drops.depth() Int => self.scopes.length()

// Leaves the innermost scope; its owners were freed by `drop_scopes` first.
fn var Drops.pop_scope() Void {
	if self.enabled { void self.scopes.pop() }
}

fn var Drops.enter_loop() Void {
	if self.enabled {
		self.loop_depths.append(self.scopes.length())
	}
}

fn var Drops.leave_loop() Void {
	if self.enabled { void self.loop_depths.pop() }
}

// The scope depth a break or continue goes back to.
fn Drops.loop_depth() Int => if self.loop_depths.is_empty() {
	0
} else {
	self.loop_depths[self.loop_depths.length() - 1]
}
