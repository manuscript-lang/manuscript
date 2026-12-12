// The control-flow graph of one function over canonical HIR, with explicit place
// operations. Ownership diagnostics and drops both read it (`facts.ms`); neither walks
// HIR again and neither matches names. `build` reports every HIR tag it has no rule
// for in `Flow.unhandled`, so a new construct is never silently ignored.
import (
	close_structs, type_copies, type_has_close, type_looks from "./copies.ms",
	NO_PLACE, Places, places_new from "./places.ms",
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_AND,
	HK_BLOCK,
	HK_BOOL_LIT,
	HK_BREAK,
	HK_BYTES_DECODE_UTF8,
	HK_BYTES_INDEX_OF_BYTE,
	HK_BYTES_VIEW,
	HK_CALL,
	HK_CAST,
	HK_CLOSURE,
	HK_CMP_EQ,
	HK_CMP_GE,
	HK_CMP_GT,
	HK_CMP_LE,
	HK_CMP_LT,
	HK_CMP_NE,
	HK_CONTINUE,
	HK_DIV_CHECKED,
	HK_ENUM_FIELD,
	HK_ENUM_INIT,
	HK_ENUM_TAG,
	HK_EXPR_STMT,
	HK_FIELD_ADDR,
	HK_FIELD_GET,
	HK_FIELD_SET,
	HK_FLOAT_LIT,
	HK_FLOAT_TO_STR,
	HK_FN_VALUE,
	HK_FOR_LIST,
	HK_FOR_RANGE,
	HK_IF,
	HK_IFACE_BOX,
	HK_IFACE_CALL,
	HK_IFACE_TO_STRING,
	HK_INDIRECT_CALL,
	HK_INLINE_SCOPE,
	HK_INT_LIT,
	HK_INT_TO_STR,
	HK_INT_TO_U32,
	HK_IS_NOT_NULL,
	HK_LIST_APPEND,
	HK_LIST_CLEAR,
	HK_LIST_CLONE,
	HK_LIST_ELEM_ADDR,
	HK_LIST_EXTEND,
	HK_LIST_FILTER,
	HK_LIST_GET,
	HK_LIST_GET_OPT,
	HK_LIST_INSERT,
	HK_LIST_JOIN,
	HK_LIST_LEN,
	HK_LIST_LIT,
	HK_LIST_MAP,
	HK_LIST_NEW,
	HK_LIST_POP,
	HK_LIST_REMOVE,
	HK_LIST_REPEAT,
	HK_LIST_SET,
	HK_LIST_SORT,
	HK_LIST_SORT_CMP,
	HK_LIST_SPLICE,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_MAP_CLEAR,
	HK_MAP_CLONE,
	HK_MAP_CONTAINS,
	HK_MAP_ELEM_ADDR,
	HK_MAP_ENTRIES,
	HK_MAP_GET,
	HK_MAP_KEYS,
	HK_MAP_LEN,
	HK_MAP_NEW,
	HK_MAP_REMOVE,
	HK_MAP_SET,
	HK_MAP_UPDATE,
	HK_MAP_VALUES,
	HK_MATCH,
	HK_MOD_CHECKED,
	HK_MUL_CHECKED,
	HK_NEG_CHECKED,
	HK_NOT,
	HK_NULL,
	HK_NULLABLE_OR,
	HK_NULLABLE_UNWRAP,
	HK_NULLABLE_WRAP,
	HK_OK_OR,
	HK_OR,
	HK_PRINT,
	HK_PROMISE_WAIT,
	HK_PTR_STORE,
	HK_RANGE_MAP,
	HK_RES_ERR,
	HK_RES_IS_OK,
	HK_RES_OK,
	HK_RES_UNWRAP_ERR,
	HK_RES_UNWRAP_OK,
	HK_RETURN,
	HK_STRUCT_INIT,
	HK_STR_CLONE,
	HK_STR_CONCAT,
	HK_STR_CONTAINS,
	HK_STR_ENDS_WITH,
	HK_STR_EQ,
	HK_STR_FIND_CHAR,
	HK_STR_INDEX_OF,
	HK_STR_IS_EMPTY,
	HK_STR_LAST_INDEX_OF,
	HK_STR_LEN,
	HK_STR_LINES,
	HK_STR_LIT,
	HK_STR_LOWER,
	HK_STR_PARSE_INT,
	HK_STR_REPEAT,
	HK_STR_REPLACE,
	HK_STR_SCALAR_AT,
	HK_STR_SCALAR_LEN,
	HK_STR_SCALAR_TEXT,
	HK_STR_SLICE,
	HK_STR_SPLIT,
	HK_STR_STARTS_WITH,
	HK_STR_TRIM,
	HK_STR_VIEW,
	HK_STR_VIEW_BYTES,
	HK_SUB_CHECKED,
	HK_TRY,
	HK_VALUE_CLONE,
	HK_WHILE,
	HK_WRITEBACK,
	HirFunc,
	HirModule from "@hir/hir.ms",
	TY_NEVER,
	TY_VOID,
	fn_ty_idx,
	is_fn_ty,
	is_nullable_ty,
	is_promise_ty,
	is_result_ty,
	is_struct_ty,
	nullable_inner,
	result_idx,
	struct_idx from "@hir/types.ms",
)

// What an event does to its place.
export FE_DEF UInt8 := 1  // a fresh value is stored (a binding, an assignment, a parameter)
export FE_READ UInt8 := 2  // the value is read or borrowed; it stays where it is
export FE_MOVE UInt8 := 3  // the value is handed to a new owner
export FE_MUTATE UInt8 := 4  // the value is changed in place
export FE_END UInt8 := 5  // the scope of the local ends (a drop point for an owner)
export FE_CLOSE UInt8 := 7  // the resource in `place` is closed at its scope's end, unless it was handed on
export FE_SET UInt8 := 8  // a new value replaces the old one in the place (an assignment)
export FE_LOOK UInt8 := 9  // like FE_BIND, always a view: a call result or record that looks at `place`
export FE_UNWIND UInt8 := 10  // a call that may park: a cancelled task leaves here, closing what it owns
export FE_TEMP UInt8 := 11  // a fresh value is used in place and dies with its statement (`node`)
export FE_COPY UInt8 := 12  // the consumer at `node` keeps a copy of the value it is handed, which stays with its owner
export FE_BIND UInt8 := 6  // `into` is bound to `place`: a view of it, or (a `var` at its last use) its new owner
// How an operand is used.
export USE_READ UInt8 := 0
export USE_TAKE UInt8 := 1
export USE_MUTATE UInt8 := 2

export type Event {
	kind UInt8
	place, node UInt32
	// For FE_BIND: the local that views or takes `place`.
	into UInt32 = NO_PLACE
	// The expression that reads the place (for a take that is not `node` itself, such
	// as a closure's capture or the source of a binding), or HIR_NONE when it is
	// `node`.
	reader UInt32 = HIR_NONE
}

export type FlowBlock {
	events List[Event]
	succs List[Int]
}

export type Flow {
	places Places
	blocks List[FlowBlock]
	// HIR tags `build` has no rule for, by node.
	unhandled List[UInt32]
	// By local: its value copies (scalars, data records), it is declared `var`, and it
	// is a parameter the caller keeps (borrowed, so only ever viewed).
	copies List[Bool]
	mutable List[Bool]
	kept List[Bool]
	// Parameters whose parts the caller keeps: every one not taken with `move`. A `var`
	// cannot start as a part of one.
	parts_kept List[Bool]
	// Locals the compiler made for itself.
	temps List[Bool]
	// Match arm pattern bindings eligible to take a whole owned scrutinee.
	match_binds List[Bool]
	// Values handed back as the function's result.
	returned List[UInt32]
	// By local: the closure environment field it was read from, or -1.
	env_fields List[Int]
	// By local: for a loop name over a list, the block after the loop, or -1.
	item_after List[Int]
	// The statements that store a call's `&` result in a `var` or a field: the stored
	// value would outlive the borrow.
	held_borrows List[UInt32] = []
	// `HK_IFACE_BOX` nodes that own (and must drop/close) their concrete payload.
	owned_boxes Set[UInt32] = Set[UInt32]()
	// `HK_CLOSURE` nodes that own (and must drop/close) their captured fields.
	owned_closures Set[UInt32] = Set[UInt32]()
	escaping_closures Set[UInt32] = Set[UInt32]()
	// `HK_FIELD_GET` nodes that move a non-copy field out of a fresh struct temporary
	// (the remaining fields of the temporary are closed/dropped in place).
	temp_field_moves Set[UInt32] = Set[UInt32]()
	// By local: its type has a `close()` method (directly or transitively).
	has_close List[Bool] = []
	// Loop item locals iterating over a temporary (non-local) list.
	temp_items Set[UInt32] = Set[UInt32]()
	// Locals that name a whole owner through a narrowing (`m := loaded` where `loaded`
	// was `M?`, or `loaded.get()`): a look, but of the whole value, so a field moved
	// out of the name leaves the owner like a field moved out of the owner itself.
	whole_looks Set[UInt32] = Set[UInt32]()
	// `FE_MOVE` nodes on a `var` parameter occurring in the RHS of an assignment to
	// that same parameter (`x = f(x)`).
	self_assign_moves Set[UInt32] = Set[UInt32]()
	// Additional held argument places borrowed by a call's `&` result binding, keyed by
	// local index.
	extra_looks Map[Int, List[UInt32]] = Map[Int, List[UInt32]]()
	// Locals whose own container or record storage is owned by this local even while
	// their elements or `&` fields alias another owner (e.g. `rs := refs(names)`).
	owns_self Set[UInt32] = Set[UInt32]()
	// Borrowed-Ok `Result` (`&T!`) temporaries and locals whose owned `Err` payload
	// must be dropped when `not is_ok` without dropping the borrowed `Ok` value.
	err_only_temps Set[UInt32] = Set[UInt32]()
	// The payloads of `error(cause)` returned by a `&` result: a borrow of `cause`.
	borrowed_errs Set[UInt32] = Set[UInt32]()
	err_only_locals Set[UInt32] = Set[UInt32]()
}

// The block control reaches by returning; it has no events.
export EXIT_BLOCK Int := 1
// The whole closure environment, as a field number.
export ENV_SELF UInt32 := 4294967295

type Loop {
	brk, cont, scopes Int
}

// Whole-program read-only tables shared across every function's CFG build in one
// ownership check, avoiding O(functions * hir_nodes) per-function copies and rebuilds.
export type FlowContext {
	cloned List[Bool]
	closes List[Bool]
	close_of Map[UInt32, UInt32]
	fn_takes List[List[Bool]]
	close_st Set[UInt32]
}

export fn flow_context_new(
	hir &HirModule, cloned List[Bool], fn_takes &List[List[Bool]] = []
) FlowContext {
	return FlowContext(
		cloned: cloned, closes: closes_of(hir), close_of: close_map(hir),
		fn_takes: fn_takes.clone(), close_st: close_structs(hir)
	)
}

type Builder {
	hir &HirModule
	func &HirFunc
	ctx &FlowContext
	// What each closure function changes of its captures, by function.
	mutates &Map[UInt32, List[UInt32]]
	flow Flow
	cur Int
	// The locals each open scope declares, innermost last.
	scopes List[List[UInt32]]
	loops List[Loop]
	// The closure this function is the body of.
	closure_at UInt32
	// The statement being built: a change is reported at its start.
	at UInt32 = HIR_NONE
	// Locals that view an entry of a list or map in place.
	entry_views List[UInt32] = []
	// The closure each local holds.
	closure_of Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	// Compiler temps bound right before scope closes solely to be returned.
	ret_temps Set[UInt32] = Set[UInt32]()
	in_return, in_promise_arg Bool = false
	// Loop item locals iterating over a temporary list whose elements are dropped with
	// the loop.
	temp_items Set[UInt32] = Set[UInt32]()
	// Locals that have a scope-close statement in this function.
	closed_locals Set[UInt32] = Set[UInt32]()
	// `var` locals initialized from a `&`-returning call that hold a view rather than owning.
	view_vars Set[UInt32] = Set[UInt32]()
	// `promise(...)` HK_CALL nodes bound to a local that does not escape this function:
	// their closure borrows its captures until awaited instead of moving them.
	local_promises Set[UInt32] = Set[UInt32]()
	read_block_depth Int = 0
	// `HK_CLOSURE` nodes passed as the entry of a local promise (including via `wrap_arg_pre` temps).
	local_promise_closures Set[UInt32] = Set[UInt32]()
	// Nesting depth of value `HK_BLOCK` expressions currently being lowered.
	value_block_depth Int = 0
	// Compiler temp locals declared inside value `HK_BLOCK`s during the current
	// statement.
	stmt_value_temps List[UInt32] = []
	// Root locals referenced by a view (`FE_BIND`/`FE_LOOK`) or closure capture.
	viewed_locals Set[UInt32] = Set[UInt32]()
	// Locals already ended (at statement end or by an inner `close_scope`).
	ended_temps Set[UInt32] = Set[UInt32]()
	// Local currently being assigned in `HK_LOCAL_SET`, or -1.
	assigning_local Int = -1
}

fn var Builder.new_block() Int {
	self.flow.blocks.append(FlowBlock(List[Event](), List[Int]()))
	return (self.flow.blocks.length() - 1).to_int_wrapping()
}

fn var Builder.emit(kind UInt8, place, node UInt32) Void {
	if (
		kind == FE_MOVE and self.assigning_local >= 0
		and place == (self.assigning_local.to_uint32() or 0)
	) {
		self.flow.self_assign_moves.add(node)
	}
	self.flow.blocks[self.cur].events.append(Event(kind, place, node))
}

fn var Builder.emit_view(
	kind UInt8, place, node, into UInt32, reader UInt32 = HIR_NONE
) Void {
	self.viewed_locals.add(self.flow.places.root(place))
	self.flow.blocks[self.cur].events.append(Event(kind, place, node, into, reader))
}

fn var Builder.edge(from, to Int) Void {
	self.flow.blocks[from].succs.append(to)
}

// Continues in `block`, reached from the current one.
fn var Builder.goto_block(block Int) Void {
	self.edge(self.cur, block)
	self.cur = block
}

// After a jump nothing runs until a block someone else reaches.
fn var Builder.dead() Void {
	self.cur = self.new_block()
}

fn var Builder.open_scope() Void {
	self.scopes.append(List[UInt32]())
}

fn var Builder.declare(local UInt32) Void {
	self.scopes[self.scopes.length() - 1].append(local)
	if (
		self.value_block_depth > 0 and self.flow.temps[local.to_int()]
		and not self.closed_locals.contains(local)
	) {
		self.stmt_value_temps.append(local)
	}
}

// Ends unviewed value-block temporaries declared during a simple statement.
fn var Builder.release_stmt_temps(mark Int, node UInt32) Void {
	if (
		self.value_block_depth > 0
		or self.stmt_value_temps.length().to_int_wrapping() <= mark
	) {
		return
	}

	var i = self.stmt_value_temps.length()

	while i.to_int_wrapping() > mark {
		i -= 1

		lid := self.stmt_value_temps[i]
		if (
			self.ended_temps.contains(lid) or self.viewed_locals.contains(lid)
			or self.ret_temps.contains(lid)
		) {
			continue
		}

		self.ended_temps.add(lid)
		self.emit(FE_END, lid, node)
	}

	while self.stmt_value_temps.length().to_int_wrapping() > mark {
		void self.stmt_value_temps.pop()
	}
}

// Ends the locals of the scopes above `keep`, innermost and latest first, without
// closing them (a jump leaves them open for the code it skips).
fn var Builder.end_scopes(keep Int, node UInt32) Void {
	var s = self.scopes.length()

	while s.to_int_wrapping() > keep {
		s -= 1

		var i = self.scopes[s].length()

		while i > 0 {
			i -= 1

			lid := self.scopes[s][i]
			if not self.ended_temps.contains(lid) {
				self.emit(FE_END, lid, node)
			}
		}
	}
}

fn var Builder.close_scope(node UInt32) Void {
	top := self.scopes.length().to_int_wrapping() - 1
	self.end_scopes(top, node)
	for lid in self.scopes[top] {
		self.ended_temps.add(lid)
	}
	void self.scopes.pop()
}

// The place an expression names: a local, or a field path of one.
fn var Builder.place_of(id UInt32) UInt32 {
	if id == HIR_NONE { return NO_PLACE }

	tag := self.hir.tag(id)
	if tag == HK_LOCAL_GET or tag == HK_LOCAL_ADDR {
		return self.hir.lhs(id)
	}
	if (
		tag == HK_NULLABLE_UNWRAP or tag == HK_RES_UNWRAP_OK or tag == HK_RES_UNWRAP_ERR
		or (tag == HK_NULLABLE_OR and self.hir.ty(self.hir.rhs(id)) == TY_NEVER)
	) {
		return self.place_of(self.hir.lhs(id))
	}

	if tag == HK_FIELD_GET or tag == HK_FIELD_ADDR or tag == HK_ENUM_FIELD {
		base := self.place_of(self.hir.lhs(id))
		if base == NO_PLACE { return NO_PLACE }

		return self.flow.places.field_of(base, self.hir.rhs(id))
	}

	return NO_PLACE
}

fn is_arith_bin_tag(tag UInt8) Bool {
	return (
		tag == HK_ADD_CHECKED or tag == HK_SUB_CHECKED or tag == HK_MUL_CHECKED
		or tag == HK_DIV_CHECKED or tag == HK_MOD_CHECKED or tag == HK_CMP_EQ
		or tag == HK_CMP_NE or tag == HK_CMP_LT or tag == HK_CMP_LE or tag == HK_CMP_GT
		or tag == HK_CMP_GE
	)
}

// Visits an operand: a named place is read, taken or changed, anything else is
fn is_iface_or_opt_iface(hir &HirModule, ty UInt32) Bool {
	t := if is_nullable_ty(ty) { nullable_inner(ty) } else { ty }
	return is_struct_ty(t) and hir.structs[struct_idx(t)].is_iface
}

// A value copies only when it has plain data and owns no resource with a `close()`.
fn Builder.copies(ty UInt32) Bool => (
	type_copies(self.hir, ty) and not type_has_close(self.hir, self.ctx.close_st, ty, 0)
)

// evaluated and its operands used the same way. Whether `id` makes a value of its own
// (a call's result, a literal, a copy) rather than naming one that already has an
// owner.
fn var Builder.fresh(id UInt32) Bool {
	tag := self.hir.tag(id)
	if self.copies(self.hir.ty(id)) { return false }

	if tag == HK_CALL {
		callee := self.hir.lhs(id).to_int()
		if callee >= self.hir.funcs.length().to_int_wrapping() { return false }

		// Every call returning an interface (or `&Iface` / `&Iface?`) hands back a
		// freshly boxed interface value that the caller drops.
		if is_iface_or_opt_iface(self.hir, self.hir.ty(id)) { return true }

		// A lender hands back the fresh value it was given: that is the result.
		lent := self.lent_arg(id)
		if lent >= 0 {
			return self.fresh(self.hir.extra[self.hir.rhs(id).to_int() + 1 + lent])
		}

		return (
			not self.hir.funcs[callee].ret_borrow
			and not type_looks(self.hir, self.hir.funcs[callee].ret_type)
		)
	}

	if tag == HK_INLINE_SCOPE {
		return self.fresh(self.hir.rhs(id))
	}
	if tag == HK_TRY {
		return self.fresh(self.hir.lhs(id))
	}
	if tag == HK_STRUCT_INIT or tag == HK_ENUM_INIT {
		return not type_looks(self.hir, self.hir.ty(id))
	}
	if tag == HK_RES_ERR { return not self.ctx.cloned[id.to_int()] }

	if tag == HK_CLOSURE {
		env := self.hir.rhs(id)
		return env != HIR_NONE and self.hir.tag(env) != HK_LOCAL_ADDR
	}

	// A method of an interface that answers a `&` borrow hands back no new value.
	if tag == HK_IFACE_CALL {
		if is_iface_or_opt_iface(self.hir, self.hir.ty(id)) { return true }

		fid := self.hir.extra[self.hir.rhs(id).to_int() + 1].to_int()
		if fid >= self.hir.funcs.length().to_int_wrapping() { return true }

		return (
			not self.hir.funcs[fid].ret_borrow
			and not type_looks(self.hir, self.hir.funcs[fid].ret_type)
		)
	}

	if tag == HK_INDIRECT_CALL {
		cty := self.hir.ty(self.hir.lhs(id))
		if not is_fn_ty(cty) { return true }

		fi := fn_ty_idx(cty)
		ret_b := (
			fi < self.hir.fn_sig_ret_borrows.length().to_int_wrapping()
			and self.hir.fn_sig_ret_borrows[fi]
		)
		ret_t := if fi < self.hir.fn_sig_rets.length().to_int_wrapping() {
			self.hir.fn_sig_rets[fi]
		} else {
			self.hir.ty(id)
		}
		return not ret_b and not type_looks(self.hir, ret_t)
	}

	return (
		tag == HK_IFACE_BOX or tag == HK_LIST_LIT or tag == HK_LIST_NEW
		or tag == HK_LIST_FILTER or tag == HK_LIST_MAP or tag == HK_RANGE_MAP
		or tag == HK_LIST_POP or tag == HK_MAP_NEW or tag == HK_STR_CONCAT
		or tag == HK_STR_SPLIT or tag == HK_STR_LINES or tag == HK_STR_SLICE
		or tag == HK_STR_SCALAR_TEXT or tag == HK_STR_REPLACE or tag == HK_STR_LOWER
		or tag == HK_STR_REPEAT or tag == HK_STR_CLONE or tag == HK_BYTES_DECODE_UTF8
		or tag == HK_LIST_CLONE or tag == HK_VALUE_CLONE or tag == HK_LIST_JOIN
		or tag == HK_LIST_REPEAT or tag == HK_MAP_CLONE or tag == HK_MAP_KEYS
		or tag == HK_MAP_VALUES or tag == HK_MAP_ENTRIES or tag == HK_INT_TO_STR
		or tag == HK_IFACE_TO_STRING or tag == HK_FLOAT_TO_STR or tag == HK_OK_OR
	)
}

// Whether `id` yields (or may yield on a branch) a fresh temporary that drops at
// statement end, so a `ret_borrow` call borrowing from `id` must copy its result.
fn var Builder.borrows_fresh(id UInt32) Bool {
	if id == HIR_NONE { return false }
	if self.fresh(id) { return true }

	tag := self.hir.tag(id)
	if tag == HK_NULLABLE_OR {
		return (
			self.borrows_fresh(self.hir.lhs(id)) or self.borrows_fresh(self.hir.rhs(id))
		)
	}
	if tag == HK_TRY or tag == HK_EXPR_STMT {
		return self.borrows_fresh(self.hir.lhs(id))
	}
	if tag == HK_INLINE_SCOPE {
		return self.borrows_fresh(self.hir.rhs(id))
	}

	if tag == HK_IF {
		ex := self.hir.rhs(id).to_int()
		return (
			self.borrows_fresh(self.hir.extra[ex])
			or self.borrows_fresh(self.hir.extra[ex + 1])
		)
	}

	if tag == HK_BLOCK and self.hir.rhs(id) > 0 {
		ex := self.hir.lhs(id).to_int()
		cnt := self.hir.rhs(id).to_int()
		return self.borrows_fresh(self.hir.extra[ex + cnt - 1])
	}

	return false
}

// Whether `place` is a loop item of a temporary list or a part of one: a view whose
// storage the list drops at loop exit, so a take of it must be handed a copy.
fn Builder.is_temp_item_part(place UInt32) Bool {
	return self.temp_items.contains(self.flow.places.root(place))
}

// Whether the call to `callee` with the arguments at `ex` hands back a borrow of a
// fresh
// temporary: with `hold` parameters only those lend the result, otherwise the first
// argument that is not copied does.
fn var Builder.borrows_fresh_lender(callee, ex Int) Bool {
	modes := self.hir.funcs[callee].param_modes.clone()
	has_hold := modes.any(m => m == 2)

	for i in 0..self.hir.extra[ex].to_int() {
		arg := self.hir.extra[ex + 1 + i]
		if self.copies(self.hir.ty(arg)) { continue }
		if has_hold and not (i < modes.length().to_int_wrapping() and modes[i] == 2) {
			continue
		}

		return self.borrows_fresh(arg)
	}

	return false
}

// Whether `id` yields a fresh owned struct value whose individual fields can be moved
// out without violating a direct `close` method on the struct itself.
fn var Builder.fresh_struct(id UInt32) Bool {
	ty := self.hir.ty(id)
	if not is_struct_ty(ty) { return false }

	si := struct_idx(ty)
	if si >= self.hir.structs.length().to_int_wrapping() { return false }
	if self.ctx.close_st.contains(self.hir.structs[si].id) { return false }
	if self.fresh(id) { return true }
	if self.hir.tag(id) == HK_TRY {
		return self.fresh(self.hir.lhs(id))
	}
	if self.hir.tag(id) == HK_FIELD_GET {
		return self.fresh_struct(self.hir.lhs(id))
	}

	return false
}

// The argument of the call `id` that comes back whole as its `&` result (the first one
// that is not a copy), or -1 when the result does not look at an argument.
fn Builder.lent_arg(id UInt32) Int {
	if is_iface_or_opt_iface(self.hir, self.hir.ty(id)) { return -1 }

	callee := self.hir.lhs(id).to_int()
	if (
		callee >= self.hir.funcs.length().to_int_wrapping()
		or not self.hir.funcs[callee].ret_borrow
	) {
		return -1
	}

	ex := self.hir.rhs(id).to_int()

	for i in 0..self.hir.extra[ex].to_int() {
		arg := self.hir.extra[ex + 1 + i]
		if self.copies(self.hir.ty(arg)) { continue }

		// Only a lender that hands the value back whole makes the result that value.
		return if self.hir.ty(arg) == self.hir.ty(id) { i } else { -1 }
	}

	return -1
}

fn var Builder.operand(id UInt32, use UInt8) Void {
	if id == HIR_NONE { return }

	if self.hir.tag(id) == HK_INLINE_SCOPE {
		self.operand(self.hir.rhs(id), use)
		return
	}

	place := self.place_of(id)

	if place != NO_PLACE {
		// A field path reads the record through it; only the path itself is taken.
		takes := (
			use == USE_TAKE and not self.ctx.cloned[id.to_int()]
			and not self.copies(self.hir.ty(id))
		)
		kind := if takes {
			FE_MOVE
		} else if use == USE_MUTATE {
			FE_MUTATE
		} else {
			FE_READ
		}
		self.emit(kind, place, if kind == FE_MUTATE { self.at } else { id })

		// An item of a temporary list stays in the list, which drops it at loop exit:
		// whoever takes it is handed a copy.
		if (
			takes and self.hir.tag(id) == HK_LOCAL_GET and self.is_temp_item_part(place)
		) {
			self.emit(FE_COPY, NO_PLACE, id)
		}

		// A name that holds a closure hands the captures on with it.
		held := self.closure_of.get(place) or HIR_NONE
		if kind == FE_MOVE and held != HIR_NONE and not self.ret_temps.contains(place) {
			self.capture(held, USE_TAKE)
		}
		return
	}

	self.expr(id, use)

	// A fresh value that is only read is used in place and dies with its statement.
	if use == USE_READ and self.fresh(id) {
		self.emit(FE_TEMP, NO_PLACE, id)
	} else if use == USE_READ and self.fresh_borrow_result(id) {
		self.flow.err_only_temps.add(id)
	}
}

// Whether `id` is a call returning a borrowed-Ok `Result` (`&T!`) whose `Err` payload
// is non-copy and owned by the caller even though `Ok` is a view.
fn var Builder.fresh_borrow_result(id UInt32) Bool {
	ty := self.hir.ty(id)
	if not is_result_ty(ty) { return false }

	ri := result_idx(ty)
	if (
		ri >= self.hir.result_errs.length().to_int_wrapping()
		or self.copies(self.hir.result_errs[ri])
	) {
		return false
	}

	tag := self.hir.tag(id)
	if tag == HK_INLINE_SCOPE {
		return self.fresh_borrow_result(self.hir.rhs(id))
	}

	if tag == HK_CALL {
		callee := self.hir.lhs(id).to_int()
		return (
			callee < self.hir.funcs.length().to_int_wrapping()
			and self.hir.funcs[callee].ret_borrow
		)
	}

	if tag == HK_IFACE_CALL {
		fid := self.hir.extra[self.hir.rhs(id).to_int() + 1].to_int()
		return (
			fid < self.hir.funcs.length().to_int_wrapping()
			and self.hir.funcs[fid].ret_borrow
		)
	}

	if tag == HK_INDIRECT_CALL {
		cty := self.hir.ty(self.hir.lhs(id))
		if not is_fn_ty(cty) { return false }

		fi := fn_ty_idx(cty)
		return (
			fi < self.hir.fn_sig_ret_borrows.length().to_int_wrapping()
			and self.hir.fn_sig_ret_borrows[fi]
		)
	}

	return false
}

fn var Builder.operands(ex, count Int, use UInt8) Void {
	for i in 0..count {
		self.operand(self.hir.extra[ex + i], use)
	}
}

fn var Builder.unknown(id UInt32) Void {
	self.flow.unhandled.append(id)
}

// Runs `visit` in a block that may be skipped, then continues after it.
fn var Builder.maybe(node, body UInt32, use UInt8) Void {
	skip := self.new_block()
	run := self.new_block()
	self.edge(self.cur, run)
	self.edge(self.cur, skip)
	self.cur = run
	self.operand(body, use)
	self.goto_block(skip)
}

// A loop whose condition is `head`: the body may run any number of times.
fn var Builder.loop_over(
	body, node UInt32, item Int, source UInt32, always_view Bool = false
) Void {
	head := self.new_block()
	run := self.new_block()
	after := self.new_block()

	// The items of a list are views of it, or its owner's own when the loop is the
	// list's last use (facts decide, reading what follows `after`).
	if item >= 0 {
		self.flow.item_after[item.to_uint64_wrapping()] = after
	}

	if item >= 0 and not self.flow.copies[item] {
		if source != NO_PLACE {
			// The items of a loop item of a temporary list are views of that list too:
			// the list's drop frees them, whichever loop is the last use of the item.
			of_temp := self.is_temp_item_part(source)
			self.emit_view(
				if always_view or of_temp { FE_LOOK } else { FE_BIND }, source, node,
				item.to_uint32() or 0
			)

			if of_temp {
				self.temp_items.add(item.to_uint32() or 0)
				self.flow.temp_items.add(item.to_uint32() or 0)
			}
		} else {
			self.temp_items.add(item.to_uint32() or 0)
			self.flow.temp_items.add(item.to_uint32() or 0)
		}
	}

	self.goto_block(head)
	self.edge(head, run)
	self.edge(head, after)
	self.cur = run
	self.loops.append(Loop(after, head, self.scopes.length().to_int_wrapping()))
	self.open_scope()

	if item >= 0 {
		local := item.to_uint32() or 0
		self.declare(local)
		self.emit(FE_DEF, local, node)
	}

	self.stmt(body)
	self.close_scope(node)
	void self.loops.pop()
	self.edge(self.cur, head)
	self.cur = after
}

// Whether every capture of the closure `id` is a value that copies.
fn var Builder.captures_copy(id UInt32) Bool {
	rhs := self.hir.rhs(id)
	if rhs == HIR_NONE or self.hir.tag(rhs) != HK_STRUCT_INIT { return true }

	ex := self.hir.rhs(rhs).to_int()

	for i in 0..self.hir.extra[ex].to_int() {
		cap := self.hir.extra[ex + 1 + i]
		if not self.copies(self.hir.ty(cap)) { return false }
	}

	return true
}

// A closure builds its environment from the captured names. One that outlives the
// statement (its value goes to a new owner) takes each capture that does not copy; the
// move is the closure's, so diagnostics name the closure.
fn var Builder.capture(id UInt32, use UInt8) Void {
	rhs := self.hir.rhs(id)
	if rhs == HIR_NONE { return }

	eff_use := if self.local_promise_closures.contains(id) { USE_READ } else { use }

	if self.hir.tag(rhs) != HK_STRUCT_INIT {
		if eff_use == USE_TAKE {
			self.flow.owned_closures.add(id)
		}
		self.operand(rhs, USE_READ)
		return
	}

	ex := self.hir.rhs(rhs).to_int()
	var has_borrowed_param = false
	var has_fresh_cap = false

	for i in 0..self.hir.extra[ex].to_int() {
		cap := self.hir.extra[ex + 1 + i]
		place := self.place_of(cap)
		if place != NO_PLACE {
			self.viewed_locals.add(self.flow.places.root(place))
		}

		pidx := place.to_int()
		is_taken_fn_param := (
			place != NO_PLACE
			and self.func.id.to_int() < self.ctx.fn_takes.length().to_int_wrapping()
			and pidx < self.ctx.fn_takes[
				self.func.id.to_int()
			].length().to_int_wrapping()
			and self.ctx.fn_takes[self.func.id.to_int()][pidx]
		)
		is_borrowed_param := (
			place != NO_PLACE
			and self.hir.tag(cap) == HK_LOCAL_GET
			and pidx < self.func.param_names.length().to_int_wrapping()
			and not is_taken_fn_param
			and (
				self.func.param_modes.is_empty()
				or pidx >= self.func.param_modes.length().to_int_wrapping()
				or self.func.param_modes[pidx] != 1
			)
		)
		if is_borrowed_param and not self.copies(self.hir.ty(cap)) {
			has_borrowed_param = true
		}

		is_fresh_cap := (
			place == NO_PLACE and self.hir.tag(cap) != HK_LOCAL_ADDR
			and not self.copies(self.hir.ty(cap))
		)
		if is_fresh_cap { has_fresh_cap = true }

		takes := (
			eff_use == USE_TAKE and place != NO_PLACE
			and self.hir.tag(cap) == HK_LOCAL_GET and not self.copies(self.hir.ty(cap))
			and not is_borrowed_param
		)

		if takes {
			self.flow.blocks[self.cur].events.append(
				Event(FE_MOVE, place, id, NO_PLACE, cap)
			)
		} else {
			self.operand(cap, if is_fresh_cap { USE_TAKE } else { USE_READ })
		}
	}

	if eff_use == USE_TAKE and not self.in_promise_arg {
		self.flow.escaping_closures.add(id)
	}
	if (eff_use == USE_TAKE or has_fresh_cap) and not has_borrowed_param {
		self.flow.owned_closures.add(id)
	}
}

// A branch of an `if` or `match`: a value when the whole has one, else a statement.
fn var Builder.branch(id UInt32, valued Bool, use UInt8) Void {
	if valued { self.operand(id, use) } else { self.stmt(id) }
}

fn var Builder.expr(id UInt32, use UInt8) Void {
	if id == HIR_NONE { return }

	tag := self.hir.tag(id)
	lhs := self.hir.lhs(id)
	rhs := self.hir.rhs(id)

	if tag == HK_INLINE_SCOPE {
		self.expr(rhs, use)
		return
	}

	if (
		tag == HK_INT_LIT or tag == HK_BOOL_LIT or tag == HK_STR_LIT
		or tag == HK_FLOAT_LIT or tag == HK_FN_VALUE or tag == HK_NULL
		or tag == HK_LIST_NEW or tag == HK_MAP_NEW
	) {
		return
	}

	if tag == HK_LOCAL_GET or tag == HK_LOCAL_ADDR {
		self.operand(id, USE_READ)
		return
	}

	// A field of something that is no place (a call result): when taking a non-copy
	// field from a fresh struct temporary, move that field out and release the rest
	// of the temporary; otherwise the record is read and dies with its statement.
	if tag == HK_FIELD_GET {
		if (
			use == USE_TAKE and not self.ctx.cloned[id.to_int()]
			and not self.copies(self.hir.ty(id)) and self.fresh_struct(lhs)
		) {
			self.flow.temp_field_moves.add(id)
			self.operand(lhs, USE_TAKE)
		} else {
			self.operand(lhs, USE_READ)
		}

		return
	}

	if tag == HK_PRINT {
		self.operand(lhs, USE_READ)
		if rhs != 0 { self.operand(rhs, USE_READ) }
		return
	}

	// One operand, read.
	if (
		tag == HK_NEG_CHECKED or tag == HK_NOT or tag == HK_CAST
		or tag == HK_IS_NOT_NULL or tag == HK_ENUM_TAG or tag == HK_ENUM_FIELD
		or tag == HK_RES_IS_OK or tag == HK_STR_LEN or tag == HK_STR_IS_EMPTY
		or tag == HK_STR_CLONE or tag == HK_INT_TO_STR or tag == HK_IFACE_TO_STRING
		or tag == HK_LIST_LEN or tag == HK_LIST_CLONE or tag == HK_VALUE_CLONE
		or tag == HK_MAP_LEN or tag == HK_MAP_CLONE or tag == HK_MAP_KEYS
		or tag == HK_MAP_VALUES or tag == HK_INT_TO_U32 or tag == HK_MAP_ENTRIES
		or tag == HK_BYTES_DECODE_UTF8 or tag == HK_STR_PARSE_INT or tag == HK_STR_LINES
		or tag == HK_STR_SCALAR_LEN or tag == HK_STR_LOWER or tag == HK_FLOAT_TO_STR
		or tag == HK_PROMISE_WAIT or tag == HK_FIELD_ADDR
	) {
		self.operand(lhs, USE_READ)
		return
	}

	// A view into a fresh temporary (`(a + b).trim()`, `(a + b).view_bytes()`) must be
	// copied before the temporary drops at statement end when the view is taken.
	if tag == HK_STR_TRIM or tag == HK_STR_VIEW_BYTES {
		tmark := self.stmt_value_temps.length()
		self.operand(lhs, USE_READ)
		if (
			use == USE_TAKE
			and (self.fresh(lhs) or self.stmt_value_temps.length() > tmark)
		) {
			self.emit(FE_COPY, NO_PLACE, id)
		}
		return
	}

	if tag == HK_RES_ERR {
		// An error value is always owned by the Result, even inside a `&T!` lender.
		kept := not self.ctx.cloned[id.to_int()]
		self.operand(lhs, if kept { USE_TAKE } else { USE_READ })
		return
	}

	// A wrapper (or the unwrapping of one) keeps its operand as the value is kept: a
	// new owner takes it, a call that only borrows the wrapper only reads it.
	if (
		tag == HK_NULLABLE_WRAP or tag == HK_NULLABLE_UNWRAP or tag == HK_IFACE_BOX
		or tag == HK_RES_OK or tag == HK_RES_UNWRAP_OK or tag == HK_RES_UNWRAP_ERR
	) {
		// A copy of the value takes nothing from its source.
		is_unwrap := (
			tag == HK_NULLABLE_UNWRAP or tag == HK_RES_UNWRAP_OK
			or tag == HK_RES_UNWRAP_ERR
		)
		kept := (
			use == USE_TAKE and not self.ctx.cloned[id.to_int()]
			and not (is_unwrap and self.copies(self.hir.ty(id)))
		)
		if tag == HK_IFACE_BOX and kept { self.flow.owned_boxes.add(id) }
		self.operand(lhs, if kept { USE_TAKE } else { USE_READ })
		return
	}

	// Two operands, read.
	if is_arith_bin_tag(tag) {
		var spine = List[UInt32]()
		var cur = id

		while cur != HIR_NONE and is_arith_bin_tag(self.hir.tag(cur)) {
			spine.append(cur)
			cur = self.hir.lhs(cur)
		}

		if cur != HIR_NONE { self.operand(cur, USE_READ) }

		var si = spine.length().to_int_wrapping() - 1

		while si >= 0 {
			self.operand(self.hir.rhs(spine[si]), USE_READ)
			si -= 1
		}

		return
	}

	if tag == HK_MAP_GET or tag == HK_LIST_GET_OPT or tag == HK_LIST_GET {
		self.operand(lhs, USE_READ)
		self.operand(rhs, USE_READ)
		if tag == HK_LIST_GET {
			self.emit(FE_UNWIND, NO_PLACE, id)
		}
		if (
			use == USE_TAKE and not self.copies(self.hir.ty(id))
			and not self.hir.raw_list_gets.contains(id)
		) {
			self.emit(FE_COPY, NO_PLACE, id)
		}
		return
	}

	if (
		tag == HK_STR_CONCAT or tag == HK_STR_EQ or tag == HK_STR_CONTAINS
		or tag == HK_STR_STARTS_WITH or tag == HK_STR_ENDS_WITH
		or tag == HK_STR_SCALAR_TEXT or tag == HK_MAP_CONTAINS or tag == HK_LIST_JOIN
		or tag == HK_STR_SPLIT or tag == HK_STR_LAST_INDEX_OF or tag == HK_STR_REPEAT
		or tag == HK_STR_INDEX_OF or tag == HK_LIST_REPEAT or tag == HK_LIST_ELEM_ADDR
		or tag == HK_MAP_ELEM_ADDR
	) {
		self.operand(lhs, USE_READ)
		self.operand(rhs, USE_READ)
		return
	}

	// An operand and a pair in the extra list, all read.
	if (
		tag == HK_STR_SLICE or tag == HK_STR_REPLACE or tag == HK_STR_SCALAR_AT
		or tag == HK_BYTES_INDEX_OF_BYTE
	) {
		self.operand(lhs, USE_READ)
		self.operands(rhs.to_int(), 2, USE_READ)
		return
	}

	if tag == HK_STR_VIEW or tag == HK_BYTES_VIEW {
		self.operand(lhs, USE_READ)
		self.operands(rhs.to_int(), 2, USE_READ)
		if use == USE_TAKE and self.fresh(lhs) {
			self.emit(FE_COPY, NO_PLACE, id)
		}
		return
	}

	if tag == HK_AND or tag == HK_OR {
		self.operand(lhs, USE_READ)
		self.maybe(id, rhs, USE_READ)
		return
	}

	// `x or d`: the payload of `x` is taken when the whole is, and `d` runs only when
	// `x` is empty.
	if tag == HK_NULLABLE_OR {
		takes := use == USE_TAKE and not self.copies(self.hir.ty(id))
		self.operand(lhs, if takes { USE_TAKE } else { USE_READ })
		self.maybe(id, rhs, if takes { USE_TAKE } else { USE_READ })
		return
	}

	if tag == HK_OK_OR {
		self.operand(lhs, USE_TAKE)
		self.operand(rhs, USE_TAKE)
		return
	}

	if tag == HK_WRITEBACK {
		// Putting an entry view back into its own slot ends the borrow without moving
		// it.
		self.operand(rhs, USE_READ)
		self.operand(lhs, USE_READ)
		return
	}

	if tag == HK_PTR_STORE {
		// A store through a named place replaces what was there.
		self.operand(rhs, USE_TAKE)

		place := self.place_of(lhs)

		if place != NO_PLACE {
			self.emit(FE_SET, place, id)
			return
		}

		self.operand(lhs, USE_MUTATE)
		return
	}

	// In-place changes of the place `lhs`.
	if (
		tag == HK_LIST_CLEAR or tag == HK_LIST_POP or tag == HK_MAP_CLEAR
		or tag == HK_LIST_SORT
	) {
		self.operand(lhs, USE_MUTATE)
		return
	}

	if tag == HK_LIST_REMOVE or tag == HK_MAP_REMOVE or tag == HK_LIST_SORT_CMP {
		self.operand(lhs, USE_MUTATE)
		self.operand(rhs, USE_READ)
		if tag == HK_LIST_REMOVE { self.emit(FE_UNWIND, NO_PLACE, id) }
		return
	}

	if tag == HK_LIST_APPEND {
		self.operand(rhs, USE_TAKE)

		place := self.place_of(rhs)
		if (
			place != NO_PLACE and self.hir.tag(rhs) != HK_LOCAL_GET
			and self.is_temp_item_part(place) and not self.ctx.cloned[rhs.to_int()]
			and not self.copies(self.hir.ty(rhs))
		) {
			self.emit(FE_COPY, NO_PLACE, id)
		}
		self.operand(lhs, USE_MUTATE)
		return
	}

	if tag == HK_LIST_EXTEND {
		self.operand(rhs, USE_READ)
		self.operand(lhs, USE_MUTATE)
		return
	}

	if tag == HK_LIST_SET or tag == HK_MAP_SET or tag == HK_LIST_INSERT {
		ex := rhs.to_int()
		key := self.hir.extra[ex]
		put := self.hir.extra[ex + 1]

		if tag == HK_MAP_SET {
			if (self.hir.tag(key) == HK_LOCAL_GET and self.hir.tag(put) != HK_LOCAL_GET) {
				self.operand(put, USE_TAKE)
				self.operand(key, USE_TAKE)
			} else {
				self.operand(key, USE_TAKE)
				self.operand(put, USE_TAKE)
			}

			self.operand(lhs, USE_MUTATE)
			return
		}

		self.operand(key, USE_READ)
		self.operand(put, USE_TAKE)
		self.operand(lhs, USE_MUTATE)
		if tag == HK_LIST_SET or tag == HK_LIST_INSERT {
			self.emit(FE_UNWIND, NO_PLACE, id)
		}
		return
	}

	if tag == HK_MAP_UPDATE {
		ex := rhs.to_int()
		self.operand(self.hir.extra[ex], USE_READ)
		self.operand(self.hir.extra[ex + 1], USE_TAKE)
		self.operand(self.hir.extra[ex + 2], USE_READ)
		self.operand(lhs, USE_MUTATE)
		return
	}

	if tag == HK_LIST_SPLICE {
		ex := rhs.to_int()
		self.operand(self.hir.extra[ex], USE_READ)
		self.operand(self.hir.extra[ex + 1], USE_READ)
		self.operand(self.hir.extra[ex + 2], USE_TAKE)
		self.operand(lhs, USE_MUTATE)
		self.emit(FE_UNWIND, NO_PLACE, id)
		return
	}

	if tag == HK_FIELD_SET {
		ex := rhs.to_int()
		self.note_held_borrow(self.hir.extra[ex + 1], id)
		self.operand(self.hir.extra[ex + 1], USE_TAKE)
		self.emit(FE_SET, self.flow.places.field_of(lhs, self.hir.extra[ex]), id)
		return
	}

	if tag == HK_STRUCT_INIT or tag == HK_ENUM_INIT {
		ex := rhs.to_int()
		var first = ex
		var looks = List[Bool]()
		if tag == HK_ENUM_INIT { first = ex + 1 }
		if tag == HK_STRUCT_INIT {
			looks = self.hir.structs[lhs.to_int()].field_borrows.clone()
		}

		count := self.hir.extra[first].to_int()

		for i in 0..count {
			// A field written `&` looks at its argument; any other takes it.
			looked := (
				tag == HK_STRUCT_INIT and i < looks.length().to_int_wrapping()
				and looks[i]
			)
			how := if looked { USE_READ } else { USE_TAKE }
			self.operand(self.hir.extra[first + 1 + i], how)
		}

		return
	}

	if tag == HK_LIST_LIT {
		ex := lhs.to_int()
		self.operands(ex + 1, self.hir.extra[ex].to_int(), USE_TAKE)
		return
	}

	if tag == HK_CALL {
		ex := rhs.to_int()
		count := self.hir.extra[ex].to_int()
		callee := lhs.to_int()
		modes := if callee < self.hir.funcs.length().to_int_wrapping() {
			self.hir.funcs[callee].param_modes.clone()
		} else {
			List[UInt32]()
		}
		var var_args = List[UInt32]()

		for i in 0..count {
			// An argument is borrowed unless its parameter is declared `move`,
			// or is a `fn`-typed parameter whose callee transfers closure ownership
			// (e.g. `promise` / `promise_when_idle`).
			takes := i < modes.length().to_int_wrapping() and modes[i] == 1
			arg := self.hir.extra[ex + 1 + i]
			is_fn_taken := (
				callee < self.ctx.fn_takes.length().to_int_wrapping()
				and i < self.ctx.fn_takes[callee].length().to_int_wrapping()
				and self.ctx.fn_takes[callee][i]
			)

			// A fresh value given to a lender becomes its result.
			handed := i == self.lent_arg(id) and self.fresh(arg)

			if is_fn_taken and self.local_promises.contains(id) {
				// A local promise borrows its closure's captures (`USE_READ`, not
				// `owned_closures`), but the runtime task still owns and frees the
				// closure shell itself — so do not emit `FE_TEMP` on a fresh
				// `HK_CLOSURE`, and move a `HK_LOCAL_GET` closure temp.
				if self.hir.tag(arg) == HK_CLOSURE {
					self.capture(arg, USE_READ)
				} else {
					self.operand(arg, USE_TAKE)
				}
			} else {
				is_var := (
					callee < self.hir.funcs.length().to_int_wrapping()
					and i < self.hir.funcs[
						callee
					].param_is_var.length().to_int_wrapping()
					and self.hir.funcs[callee].param_is_var[i]
				)
				fn_taken := not self.local_promises.contains(id) and is_fn_taken

				if is_var {
					var_args.append(arg)
				} else {
					how := if takes or handed or fn_taken {
						USE_TAKE
					} else {
						USE_READ
					}
					saved_promise := self.in_promise_arg
					if fn_taken { self.in_promise_arg = true }
					self.operand(arg, how)
					self.in_promise_arg = saved_promise
				}
			}

			self.run(arg)
		}

		for va in var_args {
			self.operand(va, USE_MUTATE)
		}
		self.emit(FE_UNWIND, NO_PLACE, id)

		// A lender returning a sub-part of a fresh temporary (e.g.
		// `first_tag(Person(...))`): the temporary drops at statement end, so the
		// caller keeps a copy of the lent part.
		if (
			callee < self.hir.funcs.length().to_int_wrapping()
			and self.hir.funcs[callee].ret_borrow and not self.copies(self.hir.ty(id))
			and self.lent_arg(id) < 0
		) {
			if self.borrows_fresh_lender(callee, ex) {
				self.emit(FE_COPY, NO_PLACE, id)
			}
		}

		// A call that never returns leaves the function.
		if (
			callee < self.hir.funcs.length().to_int_wrapping()
			and self.hir.funcs[callee].diverges
		) {
			self.edge(self.cur, EXIT_BLOCK)
			self.dead()
		}

		return
	}

	if tag == HK_INDIRECT_CALL {
		ex := rhs.to_int()
		self.operand(lhs, USE_READ)

		cty := self.hir.ty(lhs)
		argc := self.hir.extra[ex].to_int()

		if is_fn_ty(cty) {
			fi := fn_ty_idx(cty)

			for i in 0..argc {
				takes := (
					i < self.hir.fn_sig_param_modes[fi].length().to_int_wrapping()
					and self.hir.fn_sig_param_modes[fi][i] == 1
				)
				how := if takes { USE_TAKE } else { USE_READ }
				self.operand(self.hir.extra[ex + 1 + i], how)
			}
		} else {
			self.operands(ex + 1, argc, USE_READ)
		}

		for i in 0..argc {
			self.run(self.hir.extra[ex + 1 + i])
		}
		self.run(lhs)
		self.emit(FE_UNWIND, NO_PLACE, id)
		return
	}

	if tag == HK_IFACE_CALL {
		ex := rhs.to_int()
		fid := self.hir.extra[ex + 1].to_int()
		modes := if fid < self.hir.funcs.length().to_int_wrapping() {
			self.hir.funcs[fid].param_modes.clone()
		} else {
			List[UInt32]()
		}
		recv_takes := (
			fid < self.hir.funcs.length().to_int_wrapping()
			and (
				self.hir.funcs[fid].recv_move
				or (not modes.is_empty() and modes[0] == 1)
			)
		)
		self.operand(lhs, if recv_takes { USE_TAKE } else { USE_READ })

		argc := self.hir.extra[ex + 2].to_int()

		for i in 0..argc {
			// Arguments follow the receiver, which is parameter 0.
			takes := i + 1 < modes.length().to_int_wrapping() and modes[i + 1] == 1
			how := if takes { USE_TAKE } else { USE_READ }
			self.operand(self.hir.extra[ex + 3 + i], how)
			self.run(self.hir.extra[ex + 3 + i])
		}

		self.run(lhs)
		self.emit(FE_UNWIND, NO_PLACE, id)
		return
	}

	// A closure builds its environment from the captured names.
	if tag == HK_CLOSURE {
		self.capture(id, use)
		return
	}

	if tag == HK_TRY {
		// An error leaves the function. When `lhs` is a fresh temporary, `?` consumes
		// it (moving the ok payload or returning the error), so `lhs` must not also be
		// dropped as a separate temporary.
		lhs_use := if self.fresh(lhs) or self.fresh_borrow_result(lhs) {
			USE_TAKE
		} else {
			use
		}
		self.operand(lhs, lhs_use)

		fail := self.new_block()
		rest := self.new_block()
		self.edge(self.cur, fail)
		self.edge(self.cur, rest)
		self.cur = fail

		if use != USE_TAKE and is_result_ty(self.hir.ty(lhs)) {
			p := self.place_of(lhs)
			if (
				p != NO_PLACE and p == self.flow.places.root(p)
				and not self.flow.kept[p.to_int()] and not self.flow.copies[p.to_int()]
			) {
				self.emit(FE_MOVE, p, id)
			}
		}

		self.end_scopes(0, id)
		self.edge(self.cur, EXIT_BLOCK)
		self.cur = rest
		return
	}

	if tag == HK_IF {
		cond_mark := self.stmt_value_temps.length()
		self.operand(lhs, USE_READ)
		if self.hir.ty(id) == TY_VOID {
			self.release_close_temps(cond_mark.to_int_wrapping(), lhs)
		}

		ex := rhs.to_int()
		then_block := self.new_block()
		else_block := self.new_block()
		join := self.new_block()
		self.edge(self.cur, then_block)
		self.edge(self.cur, else_block)

		// A branch of an `if` that has a value is used as the `if` is: a new owner
		// takes what the branch hands on.
		valued := self.hir.ty(id) != TY_VOID
		self.cur = then_block
		self.branch(self.hir.extra[ex], valued, use)
		self.edge(self.cur, join)
		self.cur = else_block
		self.branch(self.hir.extra[ex + 1], valued, use)
		self.edge(self.cur, join)
		self.cur = join
		return
	}

	if tag == HK_MATCH {
		self.operand(lhs, USE_READ)

		var scrut = self.place_of(lhs)
		var scrut_from_call = false

		if scrut == NO_PLACE and self.hir.tag(lhs) == HK_CALL {
			cfid := self.hir.lhs(lhs).to_int()

			if (
				cfid < self.hir.funcs.length().to_int_wrapping()
				and self.hir.funcs[cfid].ret_borrow
			) {
				cex := self.hir.rhs(lhs).to_int()
				ccount := self.hir.extra[cex].to_int()
				cmodes := self.hir.funcs[cfid].param_modes.clone()
				var has_hold = false
				for cm in cmodes {
					if cm == 2 { has_hold = true }
				}

				for ci in 0..ccount {
					if (
						not has_hold
						or (ci < cmodes.length().to_int_wrapping() and cmodes[ci] == 2)
					) {
						p := self.view_place_of(self.hir.extra[cex + 1 + ci])

						if p != NO_PLACE {
							scrut = p
							scrut_from_call = true
							break
						}
					}
				}
			}
		}

		if scrut == NO_PLACE {
			vp := self.view_place_of(lhs)

			if vp != NO_PLACE {
				scrut = vp
				scrut_from_call = true
			}
		}

		scrut_root := if scrut != NO_PLACE {
			self.flow.places.root(scrut)
		} else {
			NO_PLACE
		}
		valued := self.hir.ty(id) != TY_VOID
		ex := rhs.to_int()
		var has_real_bind = false
		var scan = ex + 1

		for _arm in 0..self.hir.extra[ex].to_int() {
			bc := self.hir.extra[scan + 2].to_int()

			for b in 0..bc {
				bound := self.hir.extra[scan + 3 + b * 2]
				if (
					bound.to_int() < self.func.local_names.length().to_int_wrapping()
					and self.func.local_names[bound.to_int()] != "_"
				) {
					has_real_bind = true
				}
			}

			scan += 4 + bc * 2
		}

		if (
			has_real_bind and not scrut_from_call and scrut != NO_PLACE
			and scrut == scrut_root and self.flow.temps[scrut_root.to_int()]
		) {
			self.flow.match_binds[scrut_root.to_int().to_uint64_wrapping()] = true
		}

		var at = ex + 1
		join := self.new_block()
		start := self.cur

		for _arm in 0..self.hir.extra[ex].to_int() {
			bc := self.hir.extra[at + 2].to_int()
			body := self.hir.extra[at + 3 + bc * 2]
			arm := self.new_block()
			self.edge(start, arm)
			self.cur = arm
			self.open_scope()

			// A pattern binding views a borrowed or still-used scrutinee, or takes
			// ownership from a whole owned local scrutinee at its last use via FE_BIND.
			scrut_ty := self.hir.ty(lhs)
			scrut_is_iface := (
				is_struct_ty(scrut_ty)
				and self.hir.structs[struct_idx(scrut_ty)].is_iface
			)
			can_bind := (
				not scrut_from_call and not scrut_is_iface and scrut != NO_PLACE
				and scrut == scrut_root and bc >= 1
				and not self.flow.copies[scrut_root.to_int()]
				and not self.flow.kept[scrut_root.to_int()]
				and not self.flow.parts_kept[scrut_root.to_int()]
			)

			for b in 0..bc {
				bound := self.hir.extra[at + 3 + b * 2]
				fidx := self.hir.extra[at + 3 + b * 2 + 1]
				self.declare(bound)

				is_wild := (
					bound.to_int() < self.func.local_names.length().to_int_wrapping()
					and self.func.local_names[bound.to_int()] == "_"
				)

				if (
					not is_wild and scrut != NO_PLACE
					and not self.flow.copies[bound.to_int()]
				) {
					if can_bind {
						self.flow.match_binds[bound.to_int().to_uint64_wrapping()] = true
					}

					src := if can_bind and bc > 1 {
						self.flow.places.field_of(scrut, fidx)
					} else {
						scrut
					}
					kind := if can_bind { FE_BIND } else { FE_LOOK }
					self.emit_view(kind, src, id, bound)
				} else {
					self.flow.copies[bound.to_int().to_uint64_wrapping()] = true
					self.emit(FE_DEF, bound, id)
				}
			}

			self.branch(body, valued, use)
			self.close_scope(id)
			self.edge(self.cur, join)
			at += 4 + bc * 2
		}

		self.edge(start, join)
		self.cur = join
		return
	}

	if tag == HK_LIST_MAP or tag == HK_LIST_FILTER or tag == HK_STR_FIND_CHAR {
		ex := rhs.to_int()
		list_expr := self.hir.extra[ex]
		self.operand(list_expr, USE_READ)

		item := lhs
		src := self.place_of(list_expr)
		head := self.new_block()
		run := self.new_block()
		after := self.new_block()
		self.goto_block(head)
		self.edge(head, run)
		self.edge(head, after)
		self.cur = run

		if src != NO_PLACE and not self.flow.copies[item.to_int()] {
			self.emit_view(FE_LOOK, src, id, item)
		} else {
			self.flow.copies[item.to_int().to_uint64_wrapping()] = true
			self.emit(FE_DEF, item, id)
		}

		body_use := if tag == HK_LIST_MAP { USE_TAKE } else { USE_READ }
		self.operand(self.hir.extra[ex + 1], body_use)
		self.edge(self.cur, head)
		self.cur = after
		return
	}

	if tag == HK_RANGE_MAP {
		ex := rhs.to_int()
		self.operand(self.hir.extra[ex], USE_READ)
		self.operand(self.hir.extra[ex + 1], USE_READ)

		head := self.new_block()
		run := self.new_block()
		after := self.new_block()
		self.goto_block(head)
		self.edge(head, run)
		self.edge(head, after)
		self.cur = run
		self.emit(FE_DEF, lhs, id)
		self.operand(self.hir.extra[ex + 2], USE_TAKE)
		self.edge(self.cur, head)
		self.cur = after
		return
	}

	// A block with a value hands its last expression on as the block is used.
	if tag == HK_BLOCK {
		count := rhs.to_int()
		last := if count > 0 { self.hir.extra[lhs.to_int() + count - 1] } else { HIR_NONE }
		var value = last
		if (
			last != HIR_NONE and self.hir.tag(last) == HK_EXPR_STMT
			and not self.ctx.closes[last.to_int()]
		) {
			value = self.hir.lhs(last)
		}

		valued := (
			last != HIR_NONE
			and (self.hir.ty(id) != TY_VOID or self.hir.tag(last) == HK_EXPR_STMT)
			and (self.hir.ty(value) != TY_VOID or self.hir.tag(value) == HK_BLOCK)
		)

		if not valued {
			self.stmt(id)
			return
		}

		// What the block declares stays live until the enclosing statement ends (or
		// until the enclosing block ends if a surviving binding views it).
		self.mark_taken_temps(value, use)
		self.value_block_depth += 1
		if use == USE_READ { self.read_block_depth += 1 }
		for i in 0..count - 1 {
			self.stmt(self.hir.extra[lhs.to_int() + i])
		}
		self.operand(value, use)
		if use == USE_READ { self.read_block_depth -= 1 }
		self.value_block_depth -= 1
		return
	}

	self.unknown(id)
}

fn var Builder.mark_taken_temp_arg(arg UInt32) Void {
	var cur = arg

	while cur != HIR_NONE {
		ct := self.hir.tag(cur)

		if (
			ct == HK_NULLABLE_WRAP or ct == HK_RES_OK or ct == HK_RES_ERR
			or ct == HK_IFACE_BOX
		) {
			cur = self.hir.lhs(cur)
		} else if ct == HK_LOCAL_GET {
			lid := self.hir.lhs(cur)
			if self.flow.temps[lid.to_int()] {
				self.ret_temps.add(lid)
			}
			return
		} else {
			return
		}
	}
}

fn var Builder.mark_taken_temps(value UInt32, use UInt8) Void {
	if value == HIR_NONE { return }

	tag := self.hir.tag(value)
	lhs := self.hir.lhs(value)
	rhs := self.hir.rhs(value)

	if tag == HK_LOCAL_GET {
		if use == USE_TAKE { self.mark_taken_temp_arg(value) }
		return
	}

	if tag == HK_INLINE_SCOPE {
		self.mark_taken_temps(rhs, use)
		return
	}

	if (
		tag == HK_NULLABLE_WRAP or tag == HK_RES_OK or tag == HK_RES_ERR
		or tag == HK_IFACE_BOX
	) {
		self.mark_taken_temps(lhs, use)
		return
	}

	if (
		tag == HK_NULLABLE_UNWRAP or tag == HK_RES_UNWRAP_OK or tag == HK_RES_UNWRAP_ERR
	) {
		if (
			self.in_return and use == USE_TAKE and not self.ctx.cloned[value.to_int()]
			and not self.copies(self.hir.ty(value))
		) {
			self.mark_taken_temps(lhs, use)
		}
		return
	}

	if tag == HK_BLOCK {
		if not self.in_return { return }

		count := rhs.to_int()

		if count > 0 {
			var last = self.hir.extra[lhs.to_int() + count - 1]
			if self.hir.tag(last) == HK_EXPR_STMT {
				last = self.hir.lhs(last)
			}
			self.mark_taken_temps(last, use)
		}

		return
	}

	if tag == HK_NULLABLE_OR {
		if self.in_return and use == USE_TAKE and not self.copies(self.hir.ty(value)) {
			self.mark_taken_temps(lhs, use)
			self.mark_taken_temps(rhs, use)
		}

		return
	}

	if tag == HK_IF {
		if self.in_return and use == USE_TAKE {
			ex := rhs.to_int()
			self.mark_taken_temps(self.hir.extra[ex], use)
			self.mark_taken_temps(self.hir.extra[ex + 1], use)
		}

		return
	}

	if tag == HK_STRUCT_INIT or tag == HK_ENUM_INIT {
		ex := rhs.to_int()
		first := if tag == HK_ENUM_INIT { ex + 1 } else { ex }
		count := self.hir.extra[first].to_int()
		sid := lhs.to_int()

		for i in 0..count {
			looked := (
				tag == HK_STRUCT_INIT
				and i < self.hir.structs[sid].field_borrows.length().to_int_wrapping()
				and self.hir.structs[sid].field_borrows[i]
			)
			if not looked {
				self.mark_taken_temp_arg(self.hir.extra[first + 1 + i])
			}
		}

		return
	}

	if tag == HK_LIST_LIT {
		ex := lhs.to_int()
		count := self.hir.extra[ex].to_int()
		for i in 0..count {
			self.mark_taken_temp_arg(self.hir.extra[ex + 1 + i])
		}
		return
	}

	if tag == HK_CALL {
		fid := lhs.to_int()
		if fid >= self.hir.funcs.length().to_int_wrapping() { return }

		ex := rhs.to_int()
		count := self.hir.extra[ex].to_int()
		for i in 0..count {
			if (
				i < self.hir.funcs[fid].param_modes.length().to_int_wrapping()
				and self.hir.funcs[fid].param_modes[i] == 1
			) {
				self.mark_taken_temp_arg(self.hir.extra[ex + 1 + i])
			}
		}
	}
}

// Whether an arm of the `match` ends in one of its own pattern bindings.
fn Builder.match_yields_binding(m UInt32) Bool {
	ex := self.hir.rhs(m).to_int()
	var at = ex + 1

	for _arm in 0..self.hir.extra[ex].to_int() {
		bc := self.hir.extra[at + 2].to_int()
		var body = self.hir.extra[at + 3 + bc * 2]

		while true {
			btag := self.hir.tag(body)

			if btag == HK_BLOCK and self.hir.rhs(body) > 0 {
				bex := self.hir.lhs(body).to_int()
				body = self.hir.extra[bex + self.hir.rhs(body).to_int() - 1]
			} else if btag == HK_INLINE_SCOPE {
				body = self.hir.rhs(body)
			} else if btag == HK_EXPR_STMT {
				body = self.hir.lhs(body)
			} else {
				break
			}
		}

		if self.hir.tag(body) == HK_LOCAL_GET {
			for b in 0..bc {
				if self.hir.extra[at + 3 + b * 2] == self.hir.lhs(body) { return true }
			}
		}
		at += 4 + bc * 2
	}

	return false
}

// `into := value` where `value` names a place and the type does not copy: the new name
// views the place (or, for a `var` at the place's last use, takes it); which one is
// decided from liveness in `facts.ms`.
fn var Builder.bind(into, value, node UInt32) Bool {
	if self.ctx.cloned[value.to_int()] { return false }

	vtag := self.hir.tag(value)
	if vtag == HK_INLINE_SCOPE {
		return self.bind(into, self.hir.rhs(value), node)
	}

	// `if var v = place[key]? { .. }` lowers to `probe := place[key]` and `v := probe!`:
	// the probe looks at the entry of the place and `v` at the probe.
	if (
		self.flow.temps[into.to_int()]
		and (vtag == HK_MAP_GET or vtag == HK_LIST_GET_OPT)
	) {
		at := self.place_of(self.hir.lhs(value))
		if at == NO_PLACE { return false }

		self.operand(self.hir.rhs(value), USE_READ)
		self.emit_view(FE_LOOK, at, node, into)
		self.entry_views.append(into)
		return true
	}

	if vtag == HK_NULLABLE_UNWRAP and self.hir.tag(
		self.hir.lhs(value)
	) == HK_LOCAL_GET {
		probe := self.place_of(self.hir.lhs(value))

		if probe != NO_PLACE and self.entry_views.contains(
			self.flow.places.root(probe)
		) {
			self.emit_view(FE_LOOK, probe, node, into)
			self.entry_views.append(into)
			return true
		}
	}

	if self.flow.copies[into.to_int()] { return false }

	// A record or call result that looks at an argument is a view whatever the name is.
	if vtag == HK_STRUCT_INIT or vtag == HK_CALL or vtag == HK_INDIRECT_CALL {
		return self.bind_looking(into, value, node)
	}

	if vtag == HK_BLOCK and self.hir.rhs(value) >= 2 {
		bex := self.hir.lhs(value).to_int()
		bcnt := self.hir.rhs(value).to_int()
		var last = self.hir.extra[bex + bcnt - 1]
		if self.hir.tag(last) == HK_EXPR_STMT { last = self.hir.lhs(last) }

		if (
			self.hir.tag(last) == HK_CALL
			and self.hir.lhs(
				last
			).to_int() < self.hir.funcs.length().to_int_wrapping()
			and (
				self.hir.funcs[self.hir.lhs(last).to_int()].ret_borrow
				or type_looks(
					self.hir, self.hir.funcs[self.hir.lhs(last).to_int()].ret_type
				)
			)
		) {
			var has_place = false
			cex := self.hir.rhs(last).to_int()
			ccnt := self.hir.extra[cex].to_int()
			callee := self.hir.lhs(last).to_int()
			borrows := self.hir.funcs[callee].ret_borrow

			for i in 0..ccnt {
				arg := self.hir.extra[cex + 1 + i]
				held := (
					borrows
					or (
						i < self.hir.funcs[
							callee
						].param_modes.length().to_int_wrapping()
						and self.hir.funcs[callee].param_modes[
							i
						] == 2
					)
				)

				if (
					held and not self.copies(self.hir.ty(arg))
					and self.view_place_of(arg) != NO_PLACE
				) {
					has_place = true
					break
				}
			}

			if has_place {
				self.value_block_depth += 1
				for bi in 0..bcnt - 1 {
					self.stmt(self.hir.extra[bex + bi])
				}
				self.value_block_depth -= 1
				return self.bind_looking(into, last, node)
			}
		}

		// `var entry = m.get("a") or panic(...)` lowers to `HK_BLOCK [ ..., HK_MAP_ELEM_ADDR(__mp, __mk) ]`.
		ltag := self.hir.tag(last)

		if (
			(ltag == HK_MAP_ELEM_ADDR or ltag == HK_LIST_ELEM_ADDR)
			and (
				self.hir.tag(self.hir.lhs(last)) == HK_LOCAL_ADDR
				or self.hir.tag(self.hir.lhs(last)) == HK_LOCAL_GET
			)
		) {
			init := self.block_init(value, self.hir.lhs(self.hir.lhs(last)))
			src := self.place_of(init)

			if src != NO_PLACE {
				self.value_block_depth += 1
				self.read_block_depth += 1
				for bi in 0..bcnt - 1 {
					self.stmt(self.hir.extra[bex + bi])
				}
				self.read_block_depth -= 1
				self.value_block_depth -= 1
				self.emit_view(FE_LOOK, src, node, into)
				return true
			}
		}

		// `items := match v { A(xs) => xs  _ => return .. }` lowers to `HK_BLOCK [
		// HK_LOCAL_DEF(tmp, v), HK_MATCH(tmp, ..) ]`: an arm that hands on its pattern
		// binding hands on a view of `v`, so `items` views it too.
		if (
			self.hir.tag(last) == HK_MATCH and not self.flow.mutable[into.to_int()]
			and self.hir.tag(self.hir.lhs(last)) == HK_LOCAL_GET
			and self.match_yields_binding(last)
		) {
			init := self.block_init(value, self.hir.lhs(self.hir.lhs(last)))
			src := if init != HIR_NONE {
				self.view_place_of(init)
			} else {
				NO_PLACE
			}

			if src != NO_PLACE {
				self.value_block_depth += 1
				self.read_block_depth += 1
				for bi in 0..bcnt - 1 {
					self.stmt(self.hir.extra[bex + bi])
				}
				self.expr(last, USE_READ)
				self.read_block_depth -= 1
				self.value_block_depth -= 1
				self.emit_view(FE_LOOK, src, node, into)
				return true
			}
		}

		// `r.get()` on a `&Result` view lowers to `HK_BLOCK [ HK_LOCAL_DEF(tmp, r),
		// HK_INLINE_SCOPE(..., HK_BLOCK [ chk, HK_RES_UNWRAP_OK(tmp) ]) ]`.
		if not self.flow.mutable[into.to_int()] {
			var unwrap_n = last

			for _step in 0..8 {
				ut := self.hir.tag(unwrap_n)

				if ut == HK_INLINE_SCOPE {
					unwrap_n = self.hir.rhs(unwrap_n)
					continue
				}

				if ut == HK_EXPR_STMT {
					unwrap_n = self.hir.lhs(unwrap_n)
					continue
				}

				if ut == HK_BLOCK and self.hir.rhs(unwrap_n) > 0 {
					ubex := self.hir.lhs(unwrap_n).to_int()
					ubcnt := self.hir.rhs(unwrap_n).to_int()
					unwrap_n = self.hir.extra[ubex + ubcnt - 1]
					continue
				}

				break
			}

			utag := self.hir.tag(unwrap_n)

			if (
				(utag == HK_RES_UNWRAP_OK or utag == HK_RES_UNWRAP_ERR)
				and self.hir.tag(self.hir.lhs(unwrap_n)) == HK_LOCAL_GET
			) {
				tmp_lid := self.hir.lhs(self.hir.lhs(unwrap_n))
				init := self.block_init(value, tmp_lid)

				if init != HIR_NONE {
					src := self.view_place_of(init)

					if src != NO_PLACE {
						src_root := self.flow.places.root(src)

						if (
							src != src_root or self.flow.kept[src_root.to_int()]
							or not self.flow.temps[src_root.to_int()]
						) {
							self.value_block_depth += 1
							self.read_block_depth += 1
							for bi in 0..bcnt {
								self.stmt(self.hir.extra[bex + bi])
							}
							self.read_block_depth -= 1
							self.value_block_depth -= 1
							if src == src_root {
								self.flow.whole_looks.add(into)
							}
							self.emit_view(FE_LOOK, src, node, into)
							return true
						}
					}
				}
			}
		}
	}

	if vtag == HK_TRY and self.hir.tag(self.hir.lhs(value)) == HK_CALL {
		if self.bind_looking(into, self.hir.lhs(value), node) {
			fail := self.new_block()
			rest := self.new_block()
			self.edge(self.cur, fail)
			self.edge(self.cur, rest)
			self.cur = fail
			self.end_scopes(0, value)
			self.edge(self.cur, EXIT_BLOCK)
			self.cur = rest
			return true
		}
	}

	// `v := xs.first()` and `v := m.get(k)` view an entry of the collection when non-copy.
	is_view_get := vtag == HK_LIST_GET_OPT or vtag == HK_MAP_GET

	if (
		not self.flow.mutable[into.to_int()] and not self.flow.copies[into.to_int()]
		and is_view_get
	) {
		at := self.place_of(self.hir.lhs(value))

		if at != NO_PLACE {
			self.operand(self.hir.rhs(value), USE_READ)
			self.emit_view(FE_LOOK, at, node, into)
			return true
		}
	}

	// A return temporary transfers ownership across scope closes and is never a view.
	if self.ret_temps.contains(into) { return false }

	// `v := xs.first() or d` (or `xs.get_or(i, d)` wrapped in a value block that eagerly
	// binds `d`) views the part of `xs` or a default its scope keeps.
	var or_node = HIR_NONE
	var or_block_ex = 0
	var or_block_cnt = 0

	if not self.flow.mutable[into.to_int()] {
		if vtag == HK_NULLABLE_OR {
			or_node = value
		} else if vtag == HK_BLOCK and self.hir.rhs(value) >= 2 {
			bex := self.hir.lhs(value).to_int()
			bcnt := self.hir.rhs(value).to_int()
			last := self.hir.extra[bex + bcnt - 1]

			if self.hir.tag(last) == HK_NULLABLE_OR {
				or_node = last
				or_block_ex = bex
				or_block_cnt = bcnt
			}
		}
	}

	if or_node != HIR_NONE {
		lhs := self.hir.lhs(or_node)
		ltag := self.hir.tag(lhs)

		if (
			or_block_cnt == 0 and (ltag == HK_STRUCT_INIT or ltag == HK_CALL)
			and self.bind_looking(into, lhs, node)
		) {
			self.maybe(or_node, self.hir.rhs(or_node), USE_READ)
			return true
		}

		is_view_or := ltag == HK_LIST_GET_OPT or ltag == HK_MAP_GET

		if is_view_or and not self.flow.copies[into.to_int()] {
			at := self.place_of(self.hir.lhs(lhs))

			if at != NO_PLACE {
				if or_block_cnt > 0 {
					self.value_block_depth += 1
					for bi in 0..or_block_cnt - 1 {
						self.stmt(self.hir.extra[or_block_ex + bi])
					}
					self.value_block_depth -= 1
				}

				rhs_h := self.hir.rhs(or_node)
				if self.hir.tag(rhs_h) == HK_LOCAL_GET {
					self.viewed_locals.add(self.hir.lhs(rhs_h))
				}
				self.operand(self.hir.rhs(lhs), USE_READ)
				self.maybe(or_node, rhs_h, USE_READ)
				self.emit_view(FE_LOOK, at, node, into)
				return true
			}
		}

		if or_block_cnt == 0 and self.hir.ty(self.hir.rhs(or_node)) == TY_NEVER {
			at := self.place_of(lhs)

			if at != NO_PLACE {
				self.maybe(or_node, self.hir.rhs(or_node), USE_READ)

				kind := if at == self.flow.places.root(at) { FE_BIND } else { FE_LOOK }
				self.emit_view(kind, at, node, into)
				return true
			}
		}
	}

	// A compiler temporary copies elements for sorting and the like: only a place
	// (`x`, `r.f`, or an unwrapped place) is a view for it, not a bare list element.
	if (
		self.flow.temps[into.to_int()]
		and vtag != HK_LOCAL_GET
		and vtag != HK_FIELD_GET
		and not (
			(
				vtag == HK_NULLABLE_UNWRAP or vtag == HK_RES_UNWRAP_OK
				or vtag == HK_RES_UNWRAP_ERR
			)
			and (
				self.hir.tag(self.hir.lhs(value)) == HK_LOCAL_GET
				or self.hir.tag(self.hir.lhs(value)) == HK_FIELD_GET
			)
		)
	) {
		return false
	}

	var shown = value

	// A nullable binding of a place (`o String? := r.name`) views what it wraps;
	// a mutable binding (`var o String? = ...`) owns its value so reassignment drops
	// properly and does not leak.
	var wrapped = false

	if self.hir.tag(shown) == HK_NULLABLE_WRAP {
		if self.flow.mutable[into.to_int()] { return false }

		wrapped = true
		shown = self.hir.lhs(shown)
		if self.ctx.cloned[shown.to_int()] { return false }
	}

	// An interface value is a view of what it wraps.
	var boxed = false

	if self.hir.tag(shown) == HK_IFACE_BOX {
		boxed = true
		shown = self.hir.lhs(shown)
		if self.ctx.cloned[shown.to_int()] { return false }
	}

	// The payload of a result or narrowed optional is viewed through its owner.
	var unwrapped = false

	if (
		self.hir.tag(shown) == HK_RES_UNWRAP_OK
		or self.hir.tag(shown) == HK_RES_UNWRAP_ERR
		or self.hir.tag(shown) == HK_NULLABLE_UNWRAP
	) {
		unwrapped = self.hir.tag(shown) == HK_NULLABLE_UNWRAP
		shown = self.hir.lhs(shown)
		if self.ctx.cloned[shown.to_int()] { return false }
	}

	// An entry of a list, nested to any depth through fields or list indexing
	// (`stmts[s].clauses[c]`, `grid[r][c]`), is viewed in place: the view is of the
	// enclosing list place.
	var src = NO_PLACE
	var entry_node = shown
	var entry = false

	while true {
		etag := self.hir.tag(entry_node)

		if (
			etag == HK_LIST_GET or etag == HK_LIST_ELEM_ADDR or etag == HK_MAP_ELEM_ADDR
		) {
			entry = true
			entry_node = self.hir.lhs(entry_node)
			if self.place_of(entry_node) != NO_PLACE { break }
		} else if (
			etag == HK_FIELD_GET or etag == HK_NULLABLE_UNWRAP
			or etag == HK_RES_UNWRAP_OK or etag == HK_RES_UNWRAP_ERR
		) {
			entry_node = self.hir.lhs(entry_node)
		} else {
			break
		}
	}

	if entry {
		src = self.place_of(entry_node)
	} else if self.hir.tag(shown) != HK_LOCAL_ADDR {
		src = self.place_of(shown)
	}

	if src == NO_PLACE { return false }

	// An entry is viewed in place, whether or not the name is a `var`.
	// A closure body's capture local (`clid := __env.k`) always views `__env` and
	// never takes ownership from it (the closure can run again).
	capture := self.closure_at != HIR_NONE and self.flow.places.root(src) == 0
	src_root := self.flow.places.root(src)
	temp_owner := (
		src == src_root
		and (
			self.flow.match_binds[src_root.to_int()]
			or self.flow.temps[src_root.to_int()]
		)
	)
	kind := if (
		entry or boxed or wrapped
		or (unwrapped and not self.flow.mutable[into.to_int()] and not temp_owner)
		or capture
	) {
		FE_LOOK
	} else {
		FE_BIND
	}
	if entry {
		self.entry_views.append(into)
	}
	if kind == FE_LOOK and unwrapped and not (entry or boxed or wrapped or capture) {
		if src == src_root { self.flow.whole_looks.add(into) }
	}
	self.emit_view(kind, src, node, into, shown)
	return true
}

// The place an expression views into: a direct place (`x`, `x.f`), or the enclosing
// list place of a nested list entry (`xs[i].f`, `grid[r][c]`).
fn var Builder.view_place_of(node UInt32) UInt32 {
	direct := self.place_of(node)
	if direct != NO_PLACE { return direct }

	var cur = node
	var saw_proj = false
	var block_defs = Map[UInt32, UInt32]()

	while true {
		tag := self.hir.tag(cur)

		if tag == HK_BLOCK and self.hir.rhs(cur) > 0 {
			bex := self.hir.lhs(cur).to_int()
			bcnt := self.hir.rhs(cur).to_int()

			for bi in 0..bcnt - 1 {
				st := self.hir.extra[bex + bi]
				if self.hir.tag(st) == HK_LOCAL_DEF {
					block_defs[self.hir.lhs(st)] = self.hir.rhs(st)
				}
			}

			cur = self.hir.extra[bex + bcnt - 1]
		} else if tag == HK_EXPR_STMT {
			cur = self.hir.lhs(cur)
		} else if tag == HK_INLINE_SCOPE {
			cur = self.hir.rhs(cur)
		} else if tag == HK_LOCAL_GET {
			init := block_defs.get(self.hir.lhs(cur))

			if init != null {
				cur = init
			} else {
				break
			}
		} else if tag == HK_LIST_GET {
			saw_proj = true
			cur = self.hir.lhs(cur)
			if self.place_of(cur) != NO_PLACE { break }
		} else if (
			tag == HK_FIELD_GET or tag == HK_NULLABLE_UNWRAP or tag == HK_NULLABLE_WRAP
			or tag == HK_IFACE_BOX or tag == HK_RES_UNWRAP_OK
			or tag == HK_RES_UNWRAP_ERR
		) {
			saw_proj = true
			cur = self.hir.lhs(cur)
		} else {
			break
		}
	}

	if saw_proj { return self.place_of(cur) }

	return NO_PLACE
}

// A record built with a `&` field, or a call whose result is a `&` borrow or holds one,
// looks at the first argument that names a place; the other arguments are used as
// usual.
fn var Builder.bind_looking(into, value, node UInt32) Bool {
	ex := self.hir.rhs(value).to_int()
	count := self.hir.extra[ex].to_int()
	var at = -1
	var src = NO_PLACE
	var modes = List[UInt32]()
	var looks = List[Bool]()
	var owns_storage = false

	if self.hir.tag(value) == HK_STRUCT_INIT {
		if not type_looks(self.hir, self.hir.ty(value)) { return false }

		owns_storage = true
		looks = self.hir.structs[self.hir.lhs(value).to_int()].field_borrows.clone()

		for i in 0..count {
			arg := self.hir.extra[ex + 1 + i]

			if at < 0 and i < looks.length().to_int_wrapping() and looks[i] {
				p := self.view_place_of(arg)

				if p != NO_PLACE {
					at = i
					src = p
				}
			}
		}
	} else if self.hir.tag(value) == HK_INDIRECT_CALL {
		cty := self.hir.ty(self.hir.lhs(value))
		if not is_fn_ty(cty) { return false }

		fi := fn_ty_idx(cty)
		borrows := (
			fi < self.hir.fn_sig_ret_borrows.length().to_int_wrapping()
			and self.hir.fn_sig_ret_borrows[fi]
		)
		ret_t := if fi < self.hir.fn_sig_rets.length().to_int_wrapping() {
			self.hir.fn_sig_rets[fi]
		} else {
			self.hir.ty(value)
		}
		if not borrows and not type_looks(self.hir, ret_t) { return false }

		owns_storage = not borrows
		if fi < self.hir.fn_sig_param_modes.length().to_int_wrapping() {
			modes = self.hir.fn_sig_param_modes[fi].clone()
		}

		for i in 0..count {
			arg := self.hir.extra[ex + 1 + i]
			held := borrows or (i < modes.length().to_int_wrapping() and modes[i] == 2)

			if at < 0 and held and not self.copies(self.hir.ty(arg)) {
				p := self.view_place_of(arg)

				if p != NO_PLACE {
					at = i
					src = p
				}
			}
		}
	} else {
		callee := self.hir.lhs(value).to_int()
		if callee >= self.hir.funcs.length().to_int_wrapping() { return false }

		borrows := self.hir.funcs[callee].ret_borrow
		if not borrows and not type_looks(self.hir, self.hir.funcs[callee].ret_type) {
			return false
		}

		owns_storage = not borrows
		modes = self.hir.funcs[callee].param_modes.clone()

		has_hold := modes.any(m => m == 2)
		var extras = List[UInt32]()

		for i in 0..count {
			arg := self.hir.extra[ex + 1 + i]
			held := if has_hold {
				i < modes.length().to_int_wrapping() and modes[i] == 2
			} else {
				borrows
			}

			if held and not self.copies(self.hir.ty(arg)) {
				p := self.view_place_of(arg)

				if p != NO_PLACE {
					if at < 0 {
						at = i
						src = p
					} else {
						extras.append(p)
					}
				}
			}
		}

		if not extras.is_empty() {
			self.flow.extra_looks[into.to_int()] = extras.clone()
		}
	}

	if at < 0 { return false }

	if self.hir.tag(value) == HK_INDIRECT_CALL {
		self.operand(self.hir.lhs(value), USE_READ)
	}

	for i in 0..count {
		arg := self.hir.extra[ex + 1 + i]

		if i == at {
			if self.hir.tag(arg) == HK_BLOCK or self.fresh(arg) {
				self.operand(arg, USE_READ)
			}
			continue
		}

		takes := if self.hir.tag(value) == HK_STRUCT_INIT {
			i >= looks.length().to_int_wrapping() or not looks[i]
		} else {
			i < modes.length().to_int_wrapping() and modes[i] == 1
		}
		self.operand(arg, if takes { USE_TAKE } else { USE_READ })
	}

	if owns_storage {
		self.flow.owns_self.add(into)
	}
	if self.fresh_borrow_result(value) {
		self.flow.err_only_locals.add(into)
	}
	self.emit_view(FE_LOOK, src, node, into)
	return true
}

// Notes the statement `at` when it stores the `&` result of a call: a `var` or a field
// owns what it holds, so it cannot keep a borrow of another value.
fn var Builder.note_held_borrow(value, at UInt32) Void {
	var shown = value
	var block = HIR_NONE

	// Each step moves to an operand or to the value an earlier statement gave a name.
	while true {
		tag := self.hir.tag(shown)

		if (
			tag == HK_RES_UNWRAP_OK or tag == HK_RES_UNWRAP_ERR
			or tag == HK_NULLABLE_UNWRAP
		) {
			shown = self.hir.lhs(shown)
		} else if tag == HK_BLOCK and self.hir.rhs(shown) > 0 {
			// A value block is its last statement's value.
			block = shown

			ex := self.hir.lhs(shown).to_int()
			last := self.hir.extra[ex + self.hir.rhs(shown).to_int() - 1]
			shown = if self.hir.tag(last) == HK_EXPR_STMT {
				self.hir.lhs(last)
			} else {
				last
			}
		} else if tag == HK_LOCAL_GET and block != HIR_NONE {
			// A name the block made for the value stands for what it was given.
			init := self.block_init(block, self.hir.lhs(shown))
			if init == HIR_NONE { return }

			shown = init
		} else {
			break
		}
	}

	if self.hir.tag(shown) != HK_CALL or self.ctx.cloned[shown.to_int()] { return }

	callee := self.hir.lhs(shown).to_int()
	if callee >= self.hir.funcs.length().to_int_wrapping() { return }
	if not self.hir.funcs[callee].ret_borrow { return }
	if self.copies(self.hir.ty(shown)) { return }

	// A lender that hands a fresh value back whole gives its binder that value.
	if self.fresh(shown) { return }

	modes := self.hir.funcs[callee].param_modes.clone()
	cex := self.hir.rhs(shown).to_int()
	ccnt := self.hir.extra[cex].to_int()
	has_hold_param := modes.any(m => m == 2)
	var borrows_place = false

	for ai in 0..ccnt {
		arg := self.hir.extra[cex + 1 + ai]
		is_held := if has_hold_param {
			ai < modes.length().to_int_wrapping() and modes[ai] == 2
		} else {
			not self.copies(self.hir.ty(arg))
		}

		if is_held and self.view_place_of(arg) != NO_PLACE {
			borrows_place = true
			break
		}
	}

	if not borrows_place { return }

	self.flow.held_borrows.append(at)
}

// What the value block `block` first gives to `local`, or HIR_NONE.
fn Builder.block_init(block, local UInt32) UInt32 {
	ex := self.hir.lhs(block).to_int()

	for i in 0..self.hir.rhs(block).to_int() {
		stmt := self.hir.extra[ex + i]
		if self.hir.tag(stmt) == HK_LOCAL_DEF and self.hir.lhs(stmt) == local {
			return self.hir.rhs(stmt)
		}
	}

	return HIR_NONE
}

// Notes what a new name holds: a closure it can run later, or a field of this closure's
// environment (a capture).
fn var Builder.note_closure(local, value UInt32) Void {
	if self.hir.tag(value) == HK_CLOSURE {
		self.closure_of[local] = value

		// A closure that captures nothing that needs an owner is a plain function
		// value: handing it on leaves the name usable.
		if not self.flow.mutable[local.to_int()] and self.captures_copy(value) {
			self.flow.copies[local.to_int().to_uint64_wrapping()] = true
		}
	}

	if self.closure_at == HIR_NONE or self.hir.tag(value) != HK_FIELD_GET { return }

	env := self.hir.lhs(value)
	if self.hir.tag(env) != HK_LOCAL_GET or self.hir.lhs(env) != 0 { return }

	self.flow.env_fields[local.to_int().to_uint64_wrapping()] = (
		self
		.hir
		.rhs(value)
		.to_int()
	)
}

// Running a closure value (calling it, or handing it to a callee) changes whatever its
// body changes of the captures.
fn var Builder.run(value UInt32) Void {
	var closure = value
	if self.hir.tag(value) == HK_LOCAL_GET {
		closure = self.closure_of.get(self.hir.lhs(value)) or HIR_NONE
	}
	if (
		closure == HIR_NONE or self.hir.tag(closure) != HK_CLOSURE
		or self.hir.rhs(closure) == HIR_NONE
	) {
		return
	}

	env := self.hir.rhs(closure)
	changed := (self.mutates.get(self.hir.lhs(closure)) or List[UInt32]()).clone()

	for field in changed {
		var cap = HIR_NONE

		if self.hir.tag(env) == HK_LOCAL_ADDR {
			// The environment is the address of the receiver itself.
			cap = env
		} else if self.hir.tag(env) == HK_STRUCT_INIT and field != ENV_SELF {
			cap = self.hir.extra[self.hir.rhs(env).to_int() + 1 + field.to_int()]
		}

		if cap == HIR_NONE { continue }

		tag := self.hir.tag(cap)
		if tag == HK_LOCAL_GET or tag == HK_LOCAL_ADDR {
			self.emit(FE_MUTATE, self.place_of(cap), value)
		}
	}
}

// The closure environment fields (`ENV_SELF` for the environment itself) this closure
// body changes: what running it changes of what it captured.
export fn captures_changed(flow &Flow) List[UInt32] {
	var changed = List[UInt32]()

	for block in flow.blocks {
		for event in block.events {
			if event.kind != FE_MUTATE { continue }

			local := flow.places.root(event.place).to_int()
			var field = ENV_SELF

			if flow.env_fields[local] >= 0 {
				field = flow.env_fields[local].to_uint32() or 0
			} else if local != 0 {
				continue
			}

			if not changed.contains(field) { changed.append(field) }
		}
	}

	return changed
}

// Whether a value is a part of something that exists apart from it: a name or field
// path, an entry of a collection, or the `&` result of a call.
fn Builder.is_part(id UInt32) Bool {
	tag := self.hir.tag(id)
	if tag == HK_LOCAL_GET or tag == HK_FIELD_GET { return true }
	if tag == HK_MAP_GET or tag == HK_LIST_GET or tag == HK_LIST_GET_OPT {
		return true
	}
	if tag != HK_CALL { return false }

	callee := self.hir.lhs(id).to_int()
	return (
		callee < self.hir.funcs.length().to_int_wrapping()
		and self.hir.funcs[callee].ret_borrow
	)
}

fn var Builder.stmt(id UInt32) Void {
	if id == HIR_NONE { return }

	tag := self.hir.tag(id)
	simple := (
		self.value_block_depth == 0
		and (
			tag == HK_LOCAL_DEF or tag == HK_LOCAL_SET or tag == HK_FIELD_SET
			or tag == HK_PTR_STORE or tag == HK_WRITEBACK or tag == HK_EXPR_STMT
		)
	)
	temp_mark := self.stmt_value_temps.length()
	self.stmt_body(id)

	if simple {
		releases_all := (
			tag == HK_EXPR_STMT
			or (
				(tag == HK_LOCAL_DEF or tag == HK_LOCAL_SET)
				and self.copies(self.func.local_types[self.hir.lhs(id).to_int()])
			)
		)

		if releases_all {
			self.release_stmt_temps(temp_mark.to_int_wrapping(), id)
		} else {
			self.release_close_temps(temp_mark.to_int_wrapping(), id)
		}
	} else if self.value_block_depth == 0 {
		while self.stmt_value_temps.length() > temp_mark {
			void self.stmt_value_temps.pop()
		}
	}
}

fn var Builder.release_close_temps(mark Int, at UInt32) Void {
	var i = self.stmt_value_temps.length()

	while i.to_int_wrapping() > mark {
		i -= 1

		lid := self.stmt_value_temps[i]

		if (
			self.flow.has_close[lid.to_int()] and not self.ended_temps.contains(lid)
			and not self.viewed_locals.contains(lid)
			and not self.ret_temps.contains(lid)
		) {
			self.ended_temps.add(lid)
			self.emit(FE_END, lid, at)
		}
	}

	while self.stmt_value_temps.length().to_int_wrapping() > mark {
		void self.stmt_value_temps.pop()
	}
}

fn var Builder.stmt_body(id UInt32) Void {
	// The scope's close of a resource: not a use of the value, and skipped when the
	// value was handed on.
	closing := self.ctx.close_of.get(id)

	if closing != null {
		self.emit(FE_CLOSE, closing, id)
		return
	}

	tag := self.hir.tag(id)
	lhs := self.hir.lhs(id)
	rhs := self.hir.rhs(id)
	if (
		tag != HK_BLOCK and tag != HK_IF and tag != HK_WHILE and tag != HK_FOR_LIST
		and tag != HK_FOR_RANGE and tag != HK_MATCH
	) {
		self.at = id
	}

	if tag == HK_BLOCK {
		self.open_scope()

		ex := lhs.to_int()
		cnt := rhs.to_int()

		if cnt >= 2 and not self.func.ret_borrow {
			last := self.hir.extra[ex + cnt - 1]

			if self.hir.tag(last) == HK_RETURN {
				rv := self.hir.lhs(last)

				if self.hir.tag(rv) == HK_LOCAL_GET {
					lid := self.hir.lhs(rv)
					if self.flow.temps[lid.to_int()] {
						self.ret_temps.add(lid)
					}
				}
			}
		}

		for i in 0..cnt {
			self.stmt(self.hir.extra[ex + i])
		}
		self.close_scope(id)
		return
	}

	if tag == HK_LOCAL_DEF {
		self.declare(lhs)
		self.note_closure(lhs, rhs)

		if (
			self.flow.mutable[lhs.to_int()] and not self.flow.temps[lhs.to_int()]
			and self.hir.tag(rhs) == HK_CALL and self.bind(lhs, rhs, id)
		) {
			self.view_vars.add(lhs)
			return
		}

		if self.flow.mutable[lhs.to_int()] and not self.flow.temps[lhs.to_int()] {
			self.note_held_borrow(rhs, id)
		}
		if (
			not (self.read_block_depth > 0 and self.flow.temps[lhs.to_int()])
			and self.bind(lhs, rhs, id)
		) {
			return
		}

		// A closure kept in a name looks at what it captures; the captures are handed
		// on when the name is.
		//
		// A temporary the compiler made holds a value only to use it in place.
		rtag := self.hir.tag(rhs)
		var tail_rhs = rhs
		var block_defs = Set[UInt32]()

		while true {
			tt := self.hir.tag(tail_rhs)

			if tt == HK_INLINE_SCOPE {
				tail_rhs = self.hir.rhs(tail_rhs)
			} else if tt == HK_BLOCK and self.hir.rhs(tail_rhs) > 0 {
				ex := self.hir.lhs(tail_rhs).to_int()
				cnt := self.hir.rhs(tail_rhs).to_int()

				for bi in 0..cnt - 1 {
					st := self.hir.extra[ex + bi]
					if self.hir.tag(st) == HK_LOCAL_DEF {
						block_defs.add(self.hir.lhs(st))
					}
				}

				tail_rhs = self.hir.extra[ex + cnt - 1]
			} else if tt == HK_EXPR_STMT {
				tail_rhs = self.hir.lhs(tail_rhs)
			} else {
				break
			}
		}

		var tail_from_block = false

		if not block_defs.is_empty() {
			var cur = tail_rhs

			while true {
				ct := self.hir.tag(cur)

				if (
					ct == HK_FIELD_GET or ct == HK_LIST_GET or ct == HK_LIST_GET_OPT
					or ct == HK_MAP_GET or ct == HK_ENUM_FIELD or ct == HK_RES_UNWRAP_OK
					or ct == HK_RES_UNWRAP_ERR or ct == HK_NULLABLE_UNWRAP
				) {
					cur = self.hir.lhs(cur)
				} else {
					break
				}
			}

			cp := self.place_of(cur)
			if cp != NO_PLACE and block_defs.contains(self.flow.places.root(cp)) {
				tail_from_block = true
			}
		}

		ttag := self.hir.tag(tail_rhs)
		temp_view := (
			self.flow.temps[lhs.to_int()]
			and not self.ret_temps.contains(lhs)
			and (not tail_from_block or self.read_block_depth > 0)
			and (
				self.place_of(rhs) != NO_PLACE
				or ttag == HK_FIELD_GET
				or ttag == HK_LIST_GET
				or ttag == HK_LIST_GET_OPT
				or ttag == HK_MAP_GET
				or ttag == HK_ENUM_FIELD
				or ttag == HK_RES_UNWRAP_OK
				or ttag == HK_RES_UNWRAP_ERR
				or ttag == HK_NULLABLE_UNWRAP
				or rtag == HK_NULLABLE_WRAP
				or (
					self.read_block_depth > 0 and not self.fresh(rhs)
					and not self.flow.mutable[lhs.to_int()]
				)
			)
		)

		if rtag == HK_CLOSURE {
			self.capture(
				rhs, if self.ret_temps.contains(lhs) { USE_TAKE } else { USE_READ }
			)
		} else {
			self.operand(rhs, if temp_view { USE_READ } else { USE_TAKE })
		}

		// A temporary that reads a place or element in place does not own what it
		// holds.
		if temp_view {
			self.flow.copies[lhs.to_int().to_uint64_wrapping()] = true
		}
		self.emit(FE_DEF, lhs, id)
		return
	}

	if tag == HK_LOCAL_SET and self.entry_views.contains(lhs) {
		// Assigning to an entry view writes through to the place it looks at.
		self.operand(rhs, USE_TAKE)
		self.emit(FE_READ, lhs, id)
		return
	}

	if tag == HK_LOCAL_SET {
		if (
			self.view_vars.contains(lhs) and self.hir.tag(rhs) == HK_CALL
			and self.bind(lhs, rhs, id)
		) {
			return
		}

		if not self.flow.temps[lhs.to_int()] { self.note_held_borrow(rhs, id) }

		// A name assigned a bare name views it, as a binding does.
		if self.hir.tag(rhs) == HK_LOCAL_GET and self.bind(lhs, rhs, id) { return }

		prev_assigning := self.assigning_local
		self.assigning_local = lhs.to_int()
		self.operand(rhs, USE_TAKE)
		self.assigning_local = prev_assigning
		self.emit(FE_SET, lhs, id)
		return
	}

	if tag == HK_EXPR_STMT {
		self.operand(lhs, USE_READ)
		return
	}

	if tag == HK_RETURN {
		// A `&` result looks at what it returns; any other result is a new owner.
		var value = lhs
		if self.hir.tag(value) == HK_NULLABLE_WRAP {
			value = self.hir.lhs(value)
		}
		self.flow.returned.append(value)

		// `error(cause)` of a `&` result answers a borrow of `cause` when `cause` is a
		// part of a held argument.
		if self.func.ret_borrow and self.hir.tag(value) == HK_RES_ERR {
			self.flow.borrowed_errs.add(self.hir.lhs(value))
		}

		// `a or b` hands back either operand: a `&` result is a part of what it looks
		// at only when both are parts of something; a new value among them makes the
		// whole a new value.
		var looks = self.func.ret_borrow and self.hir.tag(value) != HK_RES_ERR

		if self.hir.tag(value) == HK_NULLABLE_OR {
			parts := (
				self.is_part(self.hir.lhs(value)) and self.is_part(self.hir.rhs(value))
			)
			looks = looks and parts

			if parts {
				self.flow.returned.append(self.hir.lhs(value))
				self.flow.returned.append(self.hir.rhs(value))
			}
		}

		if looks {
			// A `&` return hands its value (or freshly boxed interface shell) to the
			// caller, so do not mark the returned expression as `FE_TEMP`, while still
			// reading (`USE_READ`) its payload so it stays borrowed.
			if self.place_of(value) != NO_PLACE {
				self.operand(value, USE_READ)
			} else {
				self.expr(value, USE_READ)
			}
		} else {
			saved_ret := self.in_return
			self.in_return = not looks
			self.operand(lhs, if looks { USE_READ } else { USE_TAKE })
			self.in_return = saved_ret
		}

		self.end_scopes(0, id)
		self.edge(self.cur, EXIT_BLOCK)
		self.dead()
		return
	}

	if tag == HK_BREAK or tag == HK_CONTINUE {
		last := self.loops.length().to_int_wrapping() - 1
		target := if tag == HK_BREAK { self.loops[last].brk } else { self.loops[last].cont }
		self.end_scopes(self.loops[last].scopes, id)
		self.edge(self.cur, target)
		self.dead()
		return
	}

	if tag == HK_WHILE {
		head := self.new_block()
		run := self.new_block()
		after := self.new_block()
		self.goto_block(head)
		self.operand(lhs, USE_READ)
		self.edge(self.cur, run)
		self.edge(self.cur, after)
		self.cur = run
		self.loops.append(Loop(after, head, self.scopes.length().to_int_wrapping()))
		self.stmt(rhs)
		void self.loops.pop()
		self.edge(self.cur, head)
		self.cur = after
		return
	}

	if tag == HK_FOR_LIST {
		ex := rhs.to_int()
		iter := self.hir.extra[ex]
		src_node := if self.hir.tag(iter) == HK_MAP_ENTRIES {
			self.hir.lhs(iter)
		} else {
			iter
		}
		source := self.place_of(src_node)

		// Temporary list iterables (`source == NO_PLACE`) stay owned by the loop
		// statement (`FE_TEMP`): `loop_over` records the item in `temp_items` so
		// `drops.ms` leaves element drops to the list's temporary drop at loop exit.
		self.operand(iter, USE_READ)
		self.loop_over(
			self.hir.extra[ex + 1], id, lhs.to_int(), source,
			self.hir.tag(iter) == HK_MAP_ENTRIES
		)
		return
	}

	if tag == HK_FOR_RANGE {
		ex := rhs.to_int()
		self.operand(self.hir.extra[ex], USE_READ)
		self.operand(self.hir.extra[ex + 1], USE_READ)
		self.loop_over(self.hir.extra[ex + 2], id, lhs.to_int(), NO_PLACE)
		return
	}

	self.expr(id, USE_READ)
}

fn move Builder.finish() Flow {
	return self.flow
}

fn close_map(hir &HirModule) Map[UInt32, UInt32] {
	var found = Map[UInt32, UInt32]()
	for i in 0..hir.scope_closes.length().to_int_wrapping() {
		found[hir.scope_closes[i]] = hir.scope_close_locals[i]
	}
	return found
}

// The statements that close a resource at the end of its scope, by node.
fn closes_of(hir &HirModule) List[Bool] {
	var closes = hir.tags.map(t => false)
	for node in hir.scope_closes {
		closes[node.to_int().to_uint64_wrapping()] = true
	}
	return closes
}

// A parameter the caller keeps: borrowed, not `var`, not a function value.
fn is_kept_param(func &HirFunc, i Int) Bool {
	if i >= func.param_names.length().to_int_wrapping() or func.param_modes.is_empty() {
		return false
	}

	is_var := i < func.param_is_var.length().to_int_wrapping() and func.param_is_var[i]
	mode := if i < func.param_modes.length().to_int_wrapping() { func.param_modes[i] } else { 0 }
	return not is_var and mode != 1 and not is_fn_ty(func.param_types[i])
}

fn keeps_parts(func &HirFunc, i Int) Bool {
	if i >= func.param_names.length().to_int_wrapping() or func.param_modes.is_empty() {
		return false
	}

	mode := if i < func.param_modes.length().to_int_wrapping() { func.param_modes[i] } else { 0 }
	return mode != 1 and not is_fn_ty(func.param_types[i])
}

fn is_promise_struct_ty(hir &HirModule, ty UInt32) Bool {
	if is_promise_ty(ty) { return true }
	if not is_struct_ty(ty) { return false }

	name := hir.structs[struct_idx(ty)].name
	return (
		name == "Promise" or name.starts_with("Promise__")
		or name.ends_with("__Promise") or name.contains("__Promise__")
	)
}

fn unwrap_promise_hk_call(hir &HirModule, node UInt32) UInt32 {
	var cur = node
	var steps = 0

	while cur != HIR_NONE and steps < 16 {
		steps += 1

		tag := hir.tag(cur)
		if tag == HK_CALL and is_promise_struct_ty(hir, hir.ty(cur)) {
			return cur
		}

		if tag == HK_EXPR_STMT {
			cur = hir.lhs(cur)
			continue
		}

		if tag == HK_INLINE_SCOPE {
			cur = hir.rhs(cur)
			continue
		}

		if tag == HK_BLOCK {
			cnt := hir.rhs(cur).to_int()
			if cnt <= 0 { return HIR_NONE }

			cur = hir.extra[hir.lhs(cur).to_int() + cnt - 1]
			continue
		}

		return HIR_NONE
	}

	return HIR_NONE
}

fn mark_local_if_get(hir &HirModule, node UInt32, var escaped &Set[UInt32]) Void {
	if node == HIR_NONE { return }

	tag := hir.tag(node)

	if tag == HK_LOCAL_GET {
		escaped.add(hir.lhs(node))
	} else if (
		tag == HK_NULLABLE_WRAP or tag == HK_RES_OK or tag == HK_RES_ERR
		or tag == HK_IFACE_BOX
	) {
		mark_local_if_get(hir, hir.lhs(node), escaped)
	}
}

fn collect_loop_declared_locals(
	hir &HirModule, root UInt32, var out &Set[UInt32]
) Void {
	if root == HIR_NONE { return }

	var stack = [root]

	while not stack.is_empty() {
		id := stack.pop() or HIR_NONE
		if id == HIR_NONE { continue }

		tag := hir.tag(id)
		lhs := hir.lhs(id)
		rhs := hir.rhs(id)

		if tag == HK_LOCAL_DEF {
			out.add(lhs)
			stack.append(rhs)
			continue
		}

		if tag == HK_BLOCK {
			ex := lhs.to_int()
			cnt := rhs.to_int()
			for i in 0..cnt {
				stack.append(hir.extra[ex + i])
			}
			continue
		}

		if tag == HK_IF {
			stack.append(lhs)

			ex := rhs.to_int()
			stack.append(hir.extra[ex])
			stack.append(hir.extra[ex + 1])
			continue
		}

		if tag == HK_WHILE {
			stack.append(lhs)
			stack.append(rhs)
			continue
		}

		if tag == HK_FOR_LIST {
			out.add(lhs)

			ex := rhs.to_int()
			stack.append(hir.extra[ex])
			stack.append(hir.extra[ex + 1])
			continue
		}

		if tag == HK_FOR_RANGE {
			out.add(lhs)

			ex := rhs.to_int()
			stack.append(hir.extra[ex])
			stack.append(hir.extra[ex + 1])
			stack.append(hir.extra[ex + 2])
			continue
		}

		if tag == HK_MATCH {
			stack.append(lhs)

			ex := rhs.to_int()
			ac := hir.extra[ex].to_int()
			var at = ex + 1

			for _arm in 0..ac {
				bc := hir.extra[at + 2].to_int()
				for b in 0..bc {
					out.add(hir.extra[at + 3 + b * 2])
				}
				stack.append(hir.extra[at + 3 + bc * 2])
				at += 4 + bc * 2
			}

			continue
		}

		if tag == HK_EXPR_STMT or tag == HK_TRY or tag == HK_RETURN {
			stack.append(lhs)
			continue
		}

		if tag == HK_INLINE_SCOPE {
			stack.append(rhs)
			continue
		}
	}
}

fn resolve_promise_closure_arg(
	hir &HirModule, pcall UInt32, closure_defs &Map[UInt32, UInt32]
) UInt32 {
	ex := hir.rhs(pcall).to_int()
	if hir.extra[ex].to_int() == 0 { return HIR_NONE }

	var arg = hir.extra[ex + 1]
	var steps = 0

	while arg != HIR_NONE and steps < 16 {
		steps += 1

		atag := hir.tag(arg)

		if atag == HK_INLINE_SCOPE {
			arg = hir.rhs(arg)
		} else if atag == HK_EXPR_STMT {
			arg = hir.lhs(arg)
		} else if atag == HK_BLOCK {
			cnt := hir.rhs(arg).to_int()
			if cnt <= 0 { break }

			arg = hir.extra[hir.lhs(arg).to_int() + cnt - 1]
		} else if atag == HK_LOCAL_GET {
			init := closure_defs.get(hir.lhs(arg))
			if init == null { break }

			arg = init
		} else {
			break
		}
	}

	if arg != HIR_NONE and hir.tag(arg) == HK_CLOSURE { return arg }

	return HIR_NONE
}

fn promise_captures_any(
	hir &HirModule, pcall UInt32, loop_locals &Set[UInt32], copies &List[Bool],
	closure_defs &Map[UInt32, UInt32]
) Bool {
	arg := resolve_promise_closure_arg(hir, pcall, closure_defs)
	if arg == HIR_NONE { return false }

	env := hir.rhs(arg)
	if env == HIR_NONE or hir.tag(env) != HK_STRUCT_INIT { return false }

	eex := hir.rhs(env).to_int()
	cnt := hir.extra[eex].to_int()

	for i in 0..cnt {
		cap := hir.extra[eex + 1 + i]
		ctag := hir.tag(cap)
		if ctag != HK_LOCAL_GET and ctag != HK_LOCAL_ADDR { continue }

		lid := hir.lhs(cap)
		if (
			loop_locals.contains(lid)
			and lid.to_int() < copies.length().to_int_wrapping()
			and not copies[lid.to_int()]
		) {
			return true
		}
	}

	return false
}

fn mark_loop_captured_promises(
	hir &HirModule, id UInt32, loop_locals &Set[UInt32], copies &List[Bool],
	var closure_defs &Map[UInt32, UInt32], var bad &Set[UInt32]
) Void {
	if id == HIR_NONE { return }

	tag := hir.tag(id)
	lhs := hir.lhs(id)
	rhs := hir.rhs(id)

	if tag == HK_WHILE {
		mark_loop_captured_promises(hir, lhs, loop_locals, copies, closure_defs, bad)

		var inner = loop_locals.clone()
		collect_loop_declared_locals(hir, rhs, inner)
		mark_loop_captured_promises(hir, rhs, inner, copies, closure_defs, bad)
		return
	}

	if tag == HK_FOR_LIST {
		ex := rhs.to_int()
		mark_loop_captured_promises(
			hir, hir.extra[ex], loop_locals, copies, closure_defs, bad
		)

		var inner = loop_locals.clone()
		inner.add(lhs)
		collect_loop_declared_locals(hir, hir.extra[ex + 1], inner)
		mark_loop_captured_promises(
			hir, hir.extra[ex + 1], inner, copies, closure_defs, bad
		)
		return
	}

	if tag == HK_FOR_RANGE {
		ex := rhs.to_int()
		mark_loop_captured_promises(
			hir, hir.extra[ex], loop_locals, copies, closure_defs, bad
		)
		mark_loop_captured_promises(
			hir, hir.extra[ex + 1], loop_locals, copies, closure_defs, bad
		)

		var inner = loop_locals.clone()
		inner.add(lhs)
		collect_loop_declared_locals(hir, hir.extra[ex + 2], inner)
		mark_loop_captured_promises(
			hir, hir.extra[ex + 2], inner, copies, closure_defs, bad
		)
		return
	}

	if tag == HK_BLOCK {
		ex := lhs.to_int()
		cnt := rhs.to_int()
		for i in 0..cnt {
			mark_loop_captured_promises(
				hir, hir.extra[ex + i], loop_locals, copies, closure_defs, bad
			)
		}
		return
	}

	if tag == HK_IF {
		mark_loop_captured_promises(hir, lhs, loop_locals, copies, closure_defs, bad)

		ex := rhs.to_int()
		mark_loop_captured_promises(
			hir, hir.extra[ex], loop_locals, copies, closure_defs, bad
		)
		mark_loop_captured_promises(
			hir, hir.extra[ex + 1], loop_locals, copies, closure_defs, bad
		)
		return
	}

	if tag == HK_MATCH {
		mark_loop_captured_promises(hir, lhs, loop_locals, copies, closure_defs, bad)

		ex := rhs.to_int()
		ac := hir.extra[ex].to_int()
		var at = ex + 1

		for _arm in 0..ac {
			bc := hir.extra[at + 2].to_int()
			mark_loop_captured_promises(
				hir, hir.extra[at + 3 + bc * 2], loop_locals, copies, closure_defs, bad
			)
			at += 4 + bc * 2
		}

		return
	}

	if tag == HK_CALL {
		ex := rhs.to_int()
		cnt := hir.extra[ex].to_int()
		for i in 0..cnt {
			mark_loop_captured_promises(
				hir, hir.extra[ex + 1 + i], loop_locals, copies, closure_defs, bad
			)
		}
		if (
			not loop_locals.is_empty() and unwrap_promise_hk_call(hir, id) == id
			and promise_captures_any(hir, id, loop_locals, copies, closure_defs)
		) {
			bad.add(id)
		}
		return
	}

	if tag == HK_STRUCT_INIT or tag == HK_ENUM_INIT {
		ex := rhs.to_int()
		first := if tag == HK_ENUM_INIT { ex + 1 } else { ex }
		cnt := hir.extra[first].to_int()
		for i in 0..cnt {
			mark_loop_captured_promises(
				hir, hir.extra[first + 1 + i], loop_locals, copies, closure_defs, bad
			)
		}
		return
	}

	if tag == HK_LIST_LIT {
		ex := lhs.to_int()
		cnt := hir.extra[ex].to_int()
		for i in 0..cnt {
			mark_loop_captured_promises(
				hir, hir.extra[ex + 1 + i], loop_locals, copies, closure_defs, bad
			)
		}
		return
	}

	if tag == HK_LOCAL_DEF or tag == HK_LOCAL_SET or tag == HK_INLINE_SCOPE {
		if tag == HK_LOCAL_DEF and rhs != HIR_NONE {
			var cur = rhs
			while cur != HIR_NONE and hir.tag(cur) == HK_INLINE_SCOPE {
				cur = hir.rhs(cur)
			}
			if cur != HIR_NONE and hir.tag(cur) == HK_CLOSURE {
				closure_defs[lhs] = cur
			}
		}

		mark_loop_captured_promises(hir, rhs, loop_locals, copies, closure_defs, bad)
		return
	}

	if tag == HK_LIST_APPEND or tag == HK_PTR_STORE or tag == HK_WRITEBACK {
		mark_loop_captured_promises(hir, lhs, loop_locals, copies, closure_defs, bad)
		mark_loop_captured_promises(hir, rhs, loop_locals, copies, closure_defs, bad)
		return
	}

	if tag == HK_FIELD_SET {
		ex := rhs.to_int()
		mark_loop_captured_promises(
			hir, hir.extra[ex + 1], loop_locals, copies, closure_defs, bad
		)
		return
	}

	if tag == HK_MAP_SET {
		ex := rhs.to_int()
		mark_loop_captured_promises(hir, lhs, loop_locals, copies, closure_defs, bad)
		mark_loop_captured_promises(
			hir, hir.extra[ex], loop_locals, copies, closure_defs, bad
		)
		mark_loop_captured_promises(
			hir, hir.extra[ex + 1], loop_locals, copies, closure_defs, bad
		)
		return
	}

	if (
		tag == HK_EXPR_STMT or tag == HK_TRY or tag == HK_RETURN
		or tag == HK_NULLABLE_WRAP or tag == HK_RES_OK or tag == HK_RES_ERR
		or tag == HK_IFACE_BOX
	) {
		mark_loop_captured_promises(hir, lhs, loop_locals, copies, closure_defs, bad)
		return
	}
}

fn local_promise_calls(
	hir &HirModule, func &HirFunc, copies &List[Bool], var local_closures &Set[UInt32]
) Set[UInt32] {
	var out = Set[UInt32]()
	if func.body == HIR_NONE { return out }

	var closure_defs = Map[UInt32, UInt32]()
	var loop_captured = Set[UInt32]()
	mark_loop_captured_promises(
		hir, func.body, Set[UInt32](), copies, closure_defs, loop_captured
	)

	var promise_defs = Map[UInt32, UInt32]()
	var promise_lists = Map[UInt32, List[UInt32]]()
	var escaped = Set[UInt32]()
	var stack = [func.body]

	while not stack.is_empty() {
		id := stack.pop() or HIR_NONE
		if id == HIR_NONE { continue }

		tag := hir.tag(id)
		lhs := hir.lhs(id)
		rhs := hir.rhs(id)

		if tag == HK_LOCAL_DEF {
			pcall := unwrap_promise_hk_call(hir, rhs)

			if pcall != HIR_NONE {
				promise_defs[lhs] = pcall
			} else if rhs != HIR_NONE and hir.tag(rhs) == HK_LIST_LIT {
				lex := hir.lhs(rhs).to_int()
				lcnt := hir.extra[lex].to_int()
				var calls = (promise_lists.get(lhs) or List[UInt32]()).clone()

				for li in 0..lcnt {
					ep := unwrap_promise_hk_call(hir, hir.extra[lex + 1 + li])
					if ep != HIR_NONE {
						calls.append(ep)
					}
				}

				if not calls.is_empty() { promise_lists[lhs] = calls }
			}

			stack.append(rhs)
			continue
		}

		if tag == HK_RETURN {
			mark_local_if_get(hir, lhs, escaped)
			stack.append(lhs)
			continue
		}

		if tag == HK_INLINE_SCOPE {
			stack.append(rhs)
			continue
		}

		if tag == HK_BLOCK {
			ex := lhs.to_int()
			cnt := rhs.to_int()
			for i in 0..cnt {
				stack.append(hir.extra[ex + i])
			}
			continue
		}

		if tag == HK_IF {
			stack.append(lhs)

			ex := rhs.to_int()
			stack.append(hir.extra[ex])
			stack.append(hir.extra[ex + 1])
			continue
		}

		if tag == HK_WHILE {
			stack.append(lhs)
			stack.append(rhs)
			continue
		}

		if tag == HK_FOR_LIST {
			ex := rhs.to_int()
			stack.append(hir.extra[ex])
			stack.append(hir.extra[ex + 1])
			continue
		}

		if tag == HK_FOR_RANGE {
			ex := rhs.to_int()
			stack.append(hir.extra[ex])
			stack.append(hir.extra[ex + 1])
			stack.append(hir.extra[ex + 2])
			continue
		}

		if tag == HK_MATCH {
			stack.append(lhs)

			ex := rhs.to_int()
			ac := hir.extra[ex].to_int()
			var at = ex + 1

			for _arm in 0..ac {
				bc := hir.extra[at + 2].to_int()
				stack.append(hir.extra[at + 3 + bc * 2])
				at += 4 + bc * 2
			}

			continue
		}

		if tag == HK_STRUCT_INIT or tag == HK_ENUM_INIT {
			ex := rhs.to_int()
			first := if tag == HK_ENUM_INIT { ex + 1 } else { ex }
			cnt := hir.extra[first].to_int()

			for i in 0..cnt {
				a := hir.extra[first + 1 + i]
				mark_local_if_get(hir, a, escaped)
				stack.append(a)
			}

			continue
		}

		if tag == HK_LIST_LIT {
			ex := lhs.to_int()
			cnt := hir.extra[ex].to_int()

			for i in 0..cnt {
				a := hir.extra[ex + 1 + i]
				mark_local_if_get(hir, a, escaped)
				stack.append(a)
			}

			continue
		}

		if tag == HK_LIST_APPEND {
			pcall := unwrap_promise_hk_call(hir, rhs)

			if (
				pcall != HIR_NONE and lhs != HIR_NONE
				and (hir.tag(lhs) == HK_LOCAL_ADDR or hir.tag(lhs) == HK_LOCAL_GET)
			) {
				lid := hir.lhs(lhs)
				var calls = (promise_lists.get(lid) or List[UInt32]()).clone()
				calls.append(pcall)
				promise_lists[lid] = calls
			}

			mark_local_if_get(hir, rhs, escaped)
			stack.append(lhs)
			stack.append(rhs)
			continue
		}

		if tag == HK_PTR_STORE or tag == HK_WRITEBACK {
			mark_local_if_get(hir, rhs, escaped)
			stack.append(lhs)
			stack.append(rhs)
			continue
		}

		if tag == HK_FIELD_SET {
			ex := rhs.to_int()
			val := hir.extra[ex + 1]
			mark_local_if_get(hir, val, escaped)
			stack.append(val)
			continue
		}

		if tag == HK_MAP_SET {
			ex := rhs.to_int()
			mark_local_if_get(hir, hir.extra[ex + 1], escaped)
			stack.append(lhs)
			stack.append(hir.extra[ex])
			stack.append(hir.extra[ex + 1])
			continue
		}

		if tag == HK_CLOSURE {
			if rhs != HIR_NONE and hir.tag(rhs) == HK_STRUCT_INIT {
				ex := hir.rhs(rhs).to_int()
				cnt := hir.extra[ex].to_int()
				for i in 0..cnt {
					mark_local_if_get(hir, hir.extra[ex + 1 + i], escaped)
				}
			}

			continue
		}

		if tag == HK_CALL {
			ex := rhs.to_int()
			cnt := hir.extra[ex].to_int()
			callee := lhs.to_int()
			cname := if callee < hir.funcs.length().to_int_wrapping() {
				hir.funcs[callee].name.clone()
			} else {
				""
			}
			is_wait := (
				callee < hir.funcs.length().to_int_wrapping()
				and (
					cname.ends_with("__wait") or cname.contains("__wait__M")
					or cname.ends_with("__close") or cname.contains("__close__M")
					or cname.ends_with(".wait") or cname.contains("__wait_all")
					or cname.contains("__wait_any") or cname.contains("__wait_first")
				)
			)

			for i in 0..cnt {
				a := hir.extra[ex + 1 + i]
				takes := (
					callee < hir.funcs.length().to_int_wrapping()
					and i < hir.funcs[callee].param_modes.length().to_int_wrapping()
					and hir.funcs[callee].param_modes[i] == 1
				)

				if i == 0 and is_wait and a != HIR_NONE {
					ap := unwrap_promise_hk_call(hir, a)

					if ap != HIR_NONE and not loop_captured.contains(ap) {
						out.add(ap)
					} else if hir.tag(a) == HK_LIST_LIT {
						lex := hir.lhs(a).to_int()
						lcnt := hir.extra[lex].to_int()

						for li in 0..lcnt {
							ep := unwrap_promise_hk_call(hir, hir.extra[lex + 1 + li])
							if ep != HIR_NONE and not loop_captured.contains(ep) {
								out.add(ep)
							}
						}
					}
				}

				if takes and not (i == 0 and is_wait) {
					mark_local_if_get(hir, a, escaped)
				}
				stack.append(a)
			}

			continue
		}

		if (
			tag == HK_EXPR_STMT or tag == HK_TRY or tag == HK_NULLABLE_WRAP
			or tag == HK_RES_OK or tag == HK_RES_ERR or tag == HK_IFACE_BOX
		) {
			stack.append(lhs)
			continue
		}

		if tag == HK_LOCAL_SET {
			mark_local_if_get(hir, rhs, escaped)
			stack.append(rhs)
			continue
		}
	}

	for lid in promise_defs.keys() {
		if not escaped.contains(lid) {
			pcall := promise_defs.get(lid) or HIR_NONE
			if pcall != HIR_NONE and not loop_captured.contains(pcall) {
				out.add(pcall)
			}
		}
	}

	for lid in promise_lists.keys() {
		if not escaped.contains(lid) {
			calls := promise_lists.get(lid)
			if calls != null {
				for pcall in calls {
					if not loop_captured.contains(pcall) {
						out.add(pcall)
					}
				}
			}
		}
	}

	for pcall in out {
		arg := resolve_promise_closure_arg(hir, pcall, closure_defs)
		if arg != HIR_NONE {
			local_closures.add(arg)
		}
	}

	return out
}

// Collects local IDs that have an explicit scope-close statement inside `func`.
fn func_closed_locals(
	hir &HirModule, func &HirFunc, close_of &Map[UInt32, UInt32]
) Set[UInt32] {
	var out = Set[UInt32]()
	if func.body == HIR_NONE or close_of.is_empty() { return out }

	var stack = [func.body]

	while not stack.is_empty() {
		id := stack.pop() or HIR_NONE
		if id == HIR_NONE { continue }

		cl := close_of.get(id)

		if cl != null {
			out.add(cl)
			continue
		}

		tag := hir.tag(id)
		lhs := hir.lhs(id)
		rhs := hir.rhs(id)

		if tag == HK_BLOCK {
			ex := lhs.to_int()
			cnt := rhs.to_int()
			for i in 0..cnt { stack.append(hir.extra[ex + i]) }
		} else if tag == HK_IF {
			ex := rhs.to_int()
			stack.append(hir.extra[ex])
			stack.append(hir.extra[ex + 1])
		} else if tag == HK_WHILE {
			stack.append(rhs)
		} else if tag == HK_FOR_LIST {
			stack.append(hir.extra[rhs.to_int() + 1])
		} else if tag == HK_FOR_RANGE {
			stack.append(hir.extra[rhs.to_int() + 2])
		} else if tag == HK_MATCH {
			ex := rhs.to_int()
			ac := hir.extra[ex].to_int()
			var at = ex + 1

			for _arm in 0..ac {
				bc := hir.extra[at + 2].to_int()
				stack.append(hir.extra[at + 3 + bc * 2])
				at += 4 + bc * 2
			}
		}
	}

	return out
}

// The graph of `func` using a precomputed whole-program `FlowContext`.
export fn build_with_context(
	hir &HirModule, func &HirFunc, ctx &FlowContext, mutates &Map[UInt32, List[UInt32]],
	closure_at UInt32
) Flow {
	var kept = (0..func.local_types.length().to_int_wrapping()).map(
		i => closure_at == HIR_NONE and is_kept_param(func, i)
	)
	var parts_kept = (0..func.local_types.length().to_int_wrapping()).map(
		i => closure_at == HIR_NONE and keeps_parts(func, i)
	)

	// Inside a closure body, parameter 0 (`__env`) holds the closure's captures and
	// is kept by the closure across calls.
	if (
		closure_at != HIR_NONE and not kept.is_empty()
		and not func.param_names.is_empty() and func.param_names[0] == "__env"
	) {
		kept[0] = true
		parts_kept[0] = true
	}

	var b = Builder(
		hir: hir,
		func: func,
		ctx: ctx,
		mutates: mutates,
		flow: Flow(
			places_new(func.local_types.length().to_int_wrapping()),
			List[FlowBlock](),
			List[UInt32](),
			func.local_types.map(
				t => (
					type_copies(hir, t) and not type_has_close(hir, ctx.close_st, t, 0)
				)
			),
			func.local_mut.clone(),
			kept,
			parts_kept,
			(0..func.local_types.length().to_int_wrapping()).map(
				i => (
					i < func.local_temp.length().to_int_wrapping()
					and func.local_temp[i]
				)
			),
			func.local_types.map(t => false),
			List[UInt32](),
			func.local_types.map(t => -1),
			func.local_types.map(t => -1),
			has_close: func.local_types.map(
				t => type_has_close(hir, ctx.close_st, t, 0)
			),
		),
		cur: 0,
		scopes: List[List[UInt32]](),
		loops: List[Loop](),
		closure_at: closure_at,
	)
	var lp_closures = Set[UInt32]()
	b.local_promises = local_promise_calls(hir, func, b.flow.copies, lp_closures)
	b.local_promise_closures = lp_closures
	b.closed_locals = func_closed_locals(hir, func, ctx.close_of)
	void b.new_block()
	void b.new_block()
	b.cur = 0
	b.open_scope()

	// Parameters are defined on entry.
	for i in 0..func.param_names.length().to_int_wrapping() {
		b.declare(i.to_uint32() or 0)
		b.emit(FE_DEF, i.to_uint32() or 0, HIR_NONE)
	}

	b.stmt(func.body)
	b.close_scope(func.body)
	b.edge(b.cur, EXIT_BLOCK)
	return b.finish()
}

// The graph of `func`: block 0 is the entry, `EXIT_BLOCK` the return.
export fn build(
	hir &HirModule, func &HirFunc, cloned List[Bool],
	mutates &Map[UInt32, List[UInt32]], closure_at UInt32,
	fn_takes &List[List[Bool]] = []
) Flow {
	ctx := flow_context_new(hir, cloned, fn_takes)
	return build_with_context(hir, func, ctx, mutates, closure_at)
}

// The nodes an explicit `.clone()` copies, by node: reading one copies the value.
export fn cloned_of(hir &HirModule) List[Bool] {
	var cloned = hir.tags.map(t => false)
	for node in hir.cloned_nodes {
		cloned[node.to_int().to_uint64_wrapping()] = true
	}
	return cloned
}
