// HIR -> packed SoA MIR lowering with explicit CFG blocks and checked arithmetic ops.
import (
	boxed_enums, boxed_opts from "./boxing.ms",
	name_closures from "./display.ms",
	synthesize_drop_glue from "./drop_glue.ms",
	MIR_NONE,
	MIR_TY_ENUM_BASE,
	MIR_TY_LIST_BASE,
	MIR_TY_MAP_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_PROMISE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_SET_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MOP_ADD_CHK,
	MOP_AND,
	MOP_BCONST,
	MOP_BRIF,
	MOP_BYTES_DECODE_UTF8,
	MOP_BYTES_INDEX_OF_BYTE,
	MOP_BYTES_VIEW,
	MOP_CALL,
	MOP_CAST,
	MOP_CLOSURE,
	MOP_CLOSURE_BORROW,
	MOP_CMP_EQ,
	MOP_CMP_GE,
	MOP_CMP_GT,
	MOP_CMP_LE,
	MOP_CMP_LT,
	MOP_CMP_NE,
	MOP_C_DATA_PTR,
	MOP_C_LOAD,
	MOP_C_SLOT,
	MOP_C_STORE,
	MOP_DIV_CHK,
	MOP_DROP,
	MOP_ENUM_FIELD,
	MOP_ENUM_INIT,
	MOP_ENUM_TAG,
	MOP_FCONST,
	MOP_FIELD_ADDR,
	MOP_FIELD_GET,
	MOP_FIELD_SET,
	MOP_FLOAT_TO_STR,
	MOP_ICONST,
	MOP_IFACE_BORROW,
	MOP_IFACE_BOX,
	MOP_IFACE_CALL,
	MOP_IFACE_IS,
	MOP_IFACE_OWN,
	MOP_IFACE_TO_STRING,
	MOP_IFACE_UNBOX,
	MOP_INDIRECT_CALL,
	MOP_INT_TO_STR,
	MOP_INT_TO_U32,
	MOP_IS_NOT_NULL,
	MOP_JMP,
	MOP_LIST_APPEND,
	MOP_LIST_CLEAR,
	MOP_LIST_CLONE,
	MOP_LIST_CONST_VIEW,
	MOP_LIST_ELEM_ADDR,
	MOP_LIST_EXTEND,
	MOP_LIST_FREE_RAW,
	MOP_LIST_GET,
	MOP_LIST_INSERT,
	MOP_LIST_JOIN,
	MOP_LIST_LEN,
	MOP_LIST_NEW,
	MOP_LIST_NEW_CAP,
	MOP_LIST_POP,
	MOP_LIST_REMOVE,
	MOP_LIST_REPEAT,
	MOP_LIST_SET,
	MOP_LIST_SORT,
	MOP_LIST_SORT_CMP,
	MOP_LIST_SPLICE,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MAP_CLEAR,
	MOP_MAP_CLONE,
	MOP_MAP_CONTAINS,
	MOP_MAP_ELEM_ADDR,
	MOP_MAP_GET,
	MOP_MAP_KEYS,
	MOP_MAP_LEN,
	MOP_MAP_NEW,
	MOP_MAP_REMOVE,
	MOP_MAP_SET,
	MOP_MAP_UPDATE,
	MOP_MAP_VALUES,
	MOP_MOD_CHK,
	MOP_MUL_CHK,
	MOP_NEG_CHK,
	MOP_NOT,
	MOP_NULL,
	MOP_NULLABLE_UNWRAP,
	MOP_NULLABLE_WRAP,
	MOP_OR,
	MOP_PRINT_INT,
	MOP_PRINT_STR,
	MOP_PROMISE_WAIT,
	MOP_PTR_LOAD,
	MOP_PTR_STORE,
	MOP_RES_ERR,
	MOP_RES_IS_OK,
	MOP_RES_OK,
	MOP_RES_UNWRAP_ERR,
	MOP_RES_UNWRAP_OK,
	MOP_RET,
	MOP_SCONST,
	MOP_STRUCT_INIT,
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
	MOP_STR_LINE_AT,
	MOP_STR_LOWER,
	MOP_STR_PARSE_INT,
	MOP_STR_REPEAT,
	MOP_STR_REPLACE,
	MOP_STR_SCALAR_AT,
	MOP_STR_SCALAR_LEN,
	MOP_STR_SCALAR_TEXT,
	MOP_STR_SLICE,
	MOP_STR_SPLIT,
	MOP_STR_SPLIT_AT,
	MOP_STR_STARTS_WITH,
	MOP_STR_TRIM,
	MOP_STR_VIEW,
	MOP_STR_VIEW_BYTES,
	MOP_SUB_CHK,
	MOP_UNWINDING,
	MOP_VALUE_COPY,
	MOP_WRAP_ADD,
	MOP_WRAP_MUL,
	MirEnum,
	MirFunc,
	MirModule,
	MirScope,
	MirStruct,
	is_scalar_binop,
	mir_func_new,
	mir_is_bytes,
	mir_is_result,
	mir_scope_of from "./mir.ms",
	mark_owners from "./needs_drop.ms",
	is_float_scalar_op, scalar_op_table from "./scalar_ops.ms",
	C_OP_ADDRESS,
	C_OP_ALIGN,
	C_OP_AS_CONST,
	C_OP_BYTES_PTR,
	C_OP_CAST,
	C_OP_CFN,
	C_OP_CMEM_PTR,
	C_OP_CONST_POINTER_TO,
	C_OP_CSTR_PTR,
	C_OP_CWSTR_PTR,
	C_OP_EQUALS,
	C_OP_LIST_PTR,
	C_OP_NONE,
	C_OP_POINTER_TO,
	C_OP_READ,
	C_OP_SIZE,
	C_OP_TO_FN,
	C_OP_WRITE from "@hir/c_ops.ms",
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
	HirModule,
	PAT_BOOL,
	PAT_ENUM,
	PAT_ERR,
	PAT_IFACE,
	PAT_INT,
	PAT_NULL,
	PAT_OK,
	PAT_STR,
	PAT_WILD,
	UnwindClose from "@hir/hir.ms",
	TY_BOOL,
	TY_FLOAT32,
	TY_FLOAT64,
	TY_INT,
	TY_INT16,
	TY_INT32,
	TY_INT8,
	TY_STRING,
	TY_UINT16,
	TY_UINT32,
	TY_UINT64,
	TY_UINT8,
	TY_VOID,
	fn_ty_idx,
	is_nullable_ty,
	is_struct_ty,
	nullable_inner,
	struct_idx from "@hir/types.ms",
	described_natives from "@natives/described.ms",
	DropSite, FnOwnFacts, OwnResult, is_copy_type from "@own/facts.ms",
	Span, span_none from "@syntax/span.ms",
)

// Module-wide read-only lowering tables threaded by move across functions so
// `lower_one_func` does not clone six maps per function.
type LowerShared {
	scope_close_local Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	adapters Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	unwinding_fns List[UInt32] = []
	scalar_fns Map[UInt32, UInt8] = Map[UInt32, UInt8]()
	close_fns Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	close_ret_tys Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	c_errno_fn, c_last_error_fn UInt32 = MIR_NONE
	// `c_fn(f)`: the C-convention entry of each top-level function `f` handed to C, by
	// `f`'s id, and the guard each entry calls first.
	c_entries Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	c_enter_fn UInt32 = MIR_NONE
	// A call through a `CFn[F]`: the callee-less signature of each `F`, by its type.
	c_calls Map[UInt32, UInt32] = Map[UInt32, UInt32]()
}

type LowerFn {
	func MirFunc
	cur UInt32
	loop_continues List[UInt32]
	loop_exits List[UInt32]
	shared LowerShared = LowerShared()
	stmt_span Span = span_none()
	drops_enabled Bool = false
	owner_locals List[Bool] = []
	drop_flags Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	move_nodes Map[UInt32, Bool] = Map[UInt32, Bool]()
	move_targets Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	skip_closes Map[UInt32, Bool] = Map[UInt32, Bool]()
	cond_closes Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	closed_locals Set[UInt32] = Set[UInt32]()
	cur_scope UInt32 = 0
	exit_drops Map[UInt32, List[DropSite]] = Map[UInt32, List[DropSite]]()
	overwrite_drops Map[UInt32, List[DropSite]] = Map[UInt32, List[DropSite]]()
	// What each call that may park closes when its task is cancelled there, and the
	// runtime's test, pause and resume of that state and the shield around a close
	// (empty when the program has none).
	unwind_drops Map[UInt32, List[DropSite]] = Map[UInt32, List[DropSite]]()
	unwind_nodes Set[UInt32] = Set[UInt32]()
	// The fresh values used in place (by node), and those made so far in the statement
	// being lowered: a local and its type, in the order they must die.
	temp_nodes Set[UInt32] = Set[UInt32]()
	// Borrowed-Ok `Result` (`&T!`) temporaries and locals whose owned `Err` payload
	// must be dropped when `not is_ok` without dropping the borrowed `Ok` value.
	err_only_temps Set[UInt32] = Set[UInt32]()
	err_only_locals Set[UInt32] = Set[UInt32]()
	err_only_temp_locs Set[UInt32] = Set[UInt32]()
	// The nodes whose consumer keeps a copy of a value that stays with its owner.
	copy_nodes Set[UInt32] = Set[UInt32]()
	pend_local List[UInt32] = []
	pend_ty List[UInt32] = []
	pend_flag List[UInt32] = []
	panic_fn UInt32 = MIR_NONE
	// The statement that closes each resource local of the function, by local.
	unwind_closes Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	// Interned `List[Int]` type for freeing backing arrays whose elements were moved.
	int_list_ty UInt32 = 0
	// When inside `close_at_unwind`, the block running `shield_out` so a faulting
	// close still unshields and lets remaining closes and drops run.
	unwind_close_cont UInt32 = MIR_NONE
	// `HK_IFACE_BOX` nodes that own their concrete payload (drop/close + free).
	owned_boxes Set[UInt32] = Set[UInt32]()
	// `HK_CLOSURE` nodes that own their captured fields (drop/close + free).
	owned_closures Set[UInt32] = Set[UInt32]()
	// `HK_FIELD_GET` nodes that move a non-copy field out of a fresh struct temporary.
	temp_field_moves Set[UInt32] = Set[UInt32]()
	func_ret_borrow Bool = false
	// The parameters the callee only borrows (not `move`): a `&` result that hands one
	// of their errors on gives the caller a copy.
	borrowed_params Set[UInt32] = Set[UInt32]()
	// Set while the drops of the scope's locals run: a close that fails there is the
	// function's close error. A temporary's close that fails faults.
	records_close_errors Bool = false
	// Place tree from `tools/ms1/flow` (indices `0..locals` have parent `PLACE_NONE`).
	place_parent List[UInt32] = []
	place_field List[UInt32] = []
	place_children List[List[UInt32]] = []
	place_child_map Map[Int, UInt32] = Map[Int, UInt32]()
	// Overwritten resources whose close is deferred to enclosing scope exit in LIFO
	// order.
	deferred_scopes List[List[DeferredClose]] = []
	deferred_init_flags List[UInt32] = []
	max_declared_lid UInt32 = 0
	user_locals List[Bool] = []
	loop_deferred_depths List[Int] = []
	owned_for_loops List[OwnedForLoop] = []
	unwind_block_cache Map[String, UInt32] = Map[String, UInt32]()
	close_err_loc, close_err_flag, incompat_close_err_flag UInt32 = MIR_NONE
	c_wb_dest List[UInt32] = []
	c_wb_slot List[UInt32] = []
	c_wb_ty List[UInt32] = []
}

type OwnedForLoop {
	list_loc, idx_loc, len_loc, list_ty, elem_ty UInt32
}

type DeferredClose {
	loc, ty, flag, after_lid UInt32
}

PLACE_NONE UInt32 := 4294967295

fn place_child_key(
	parent,
	field UInt32,
) Int => (parent.to_int() * 65536 + field.to_int())

fn is_iface_mir_ty(hir HirModule, ty UInt32) Bool {
	if ty < MIR_TY_STRUCT_BASE or ty >= MIR_TY_ENUM_BASE { return false }

	si := (ty - MIR_TY_STRUCT_BASE).to_int()
	return si < hir.structs.length() and hir.structs[si].is_iface
}

fn is_fresh_iface_expr(hir HirModule, node UInt32) Bool {
	if node == HIR_NONE { return true }

	tag := hir.tag(node)

	if tag == HK_BLOCK {
		ex := hir.lhs(node).to_int()
		cnt := hir.extra[ex].to_int()
		if cnt == 0 { return true }

		return is_fresh_iface_expr(hir, hir.extra[ex + cnt])
	}

	return (
		tag == HK_IFACE_BOX
		or tag == HK_CALL
		or tag == HK_IFACE_CALL
		or tag == HK_INDIRECT_CALL
		or tag == HK_IF
		or tag == HK_MATCH
		or tag == HK_NULLABLE_OR
		or tag == HK_OK_OR
		or tag == HK_TRY
	)
}

fn var LowerFn.own_iface_val(
	hir HirModule,
	expr,
	val,
	ty UInt32,
	move span Span,
) UInt32 {
	tail := branch_tail_node(hir, expr)
	if (
		is_iface_mir_ty(hir, ty)
		and not is_fresh_iface_expr(hir, expr)
		and not self.move_nodes.contains(tail)
	) {
		return self.func.emit(self.cur, MOP_IFACE_OWN, ty, val, 0, span)
	}

	return val
}

// Ends the function as a cancelled task leaves it: after the call `result` of `node`,
// the task's `unwinding` byte is tested and, when set, the locals live at the call are
// closed as at a `return`, the cancel is set aside while they close, and the function
// returns an undefined value. The callee that unwound returned an undefined result, so
// it is not closed here. Answers `result`. Whether a call of the runtime function that
// `op` replaces has the operand and result types the instruction takes: Int operands
// for the bit operations, Float64 for the float ones.
fn LowerFn.scalar_call_fits(op UInt8, vals List[UInt32], ty UInt32) Bool {
	want := if is_float_scalar_op(op) { TY_FLOAT64 } else { TY_INT }
	count := if is_scalar_binop(op) { 2 } else { 1 }
	if vals.length() != count or ty != want { return false }

	for v in vals {
		if self.func.tys[v.to_int()] != want { return false }
	}
	return true
}

// A list literal of Int literals that is only read (indexed) is a borrowed view of
// constant data, not a list built at run time: a module constant such as a table of
// round constants is read this way at every use (MIR_NONE when `node` is anything
// else).
fn var LowerFn.const_list_view(hir HirModule, node UInt32, move span Span) UInt32 {
	if hir.tag(node) != HK_LIST_LIT { return MIR_NONE }

	ex := hir.lhs(node).to_int()
	cnt := hir.extra[ex].to_int()
	if cnt == 0 { return MIR_NONE }

	var values = List[Int]()

	for i in 0..cnt {
		item := hir.extra[ex + 1 + i]
		if hir.tag(
			item
		) != HK_INT_LIT or hir.ty(item) != TY_INT { return MIR_NONE }

		values.append(hir.ints[hir.lhs(item).to_int()])
	}

	id := self.func.add_list_const(values)
	return self.func.emit(self.cur, MOP_LIST_CONST_VIEW, hir.ty(node), id, 0, span)
}

// The address a `Ptr[T]` holds: its one word.
fn var LowerFn.c_address(ptr UInt32, move span Span) UInt32 {
	return self.func.emit(self.cur, MOP_FIELD_GET, TY_INT, ptr, 0, span)
}

// A `Ptr` of type `ty` holding `address`.
fn var LowerFn.c_pointer(ty, address UInt32, move span Span) UInt32 {
	mex := self.func.push_extra(1)
	_v := self.func.push_extra(address)
	return self.func.emit(
		self.cur,
		MOP_STRUCT_INIT,
		ty,
		struct_idx(ty).to_uint32() or 0,
		mex,
		span,
	)
}

fn var LowerFn.c_int(value Int, move span Span) UInt32 {
	at := self.func.add_int(value)
	return self.func.emit(self.cur, MOP_ICONST, TY_INT, at, 0, span)
}

// The operations of @std/c.ms (`c_ops.ms`), as instructions: a `Ptr`/`ConstPtr` is
// one word holding an address, and a read or write is one load or store of a C value
// or C struct in C layout.
fn var LowerFn.lower_c_op(
	hir HirModule,
	op UInt8,
	c_type_arg UInt32,
	param_types,
	vals List[UInt32],
	ty UInt32,
	move span Span,
) UInt32 {
	if op == C_OP_SIZE {
		return self.c_int(c_elem_size(hir, c_type_arg), span)
	}

	if op == C_OP_ALIGN {
		var align = 1
		void c_elem_size_align(hir, c_type_arg, align)
		return self.c_int(align, span)
	}

	if op == C_OP_CSTR_PTR or op == C_OP_CWSTR_PTR {
		buf_ty := hir.structs[struct_idx(param_types[0])].field_types[0]
		buf := self.func.emit(self.cur, MOP_FIELD_GET, buf_ty, vals[0], 0, span.clone())
		raw := self.func.emit(self.cur, MOP_C_DATA_PTR, TY_INT, buf, 0, span.clone())
		return self.c_pointer(ty, raw, span)
	}

	if op == C_OP_CMEM_PTR {
		opt_ty := hir.structs[struct_idx(param_types[0])].field_types[1]
		inner_ty := nullable_inner(opt_ty)
		opt_v := self.func.emit(
			self.cur,
			MOP_FIELD_GET,
			opt_ty,
			vals[0],
			1,
			span.clone(),
		)
		has := self.func.emit(
			self.cur,
			MOP_IS_NOT_NULL,
			TY_BOOL,
			opt_v,
			0,
			span.clone(),
		)
		out_loc := self.func.add_local(TY_INT)
		some_blk := self.func.new_block()
		none_blk := self.func.new_block()
		done_blk := self.func.new_block()
		bex := self.func.push_extra(some_blk)
		_e := self.func.push_extra(none_blk)
		self.func.terminate(self.cur, MOP_BRIF, has, bex, span.clone())
		self.cur = some_blk

		unw := self.func.emit(
			self.cur,
			MOP_NULLABLE_UNWRAP,
			inner_ty,
			opt_v,
			0,
			span.clone(),
		)
		some_addr := self.c_address(unw, span.clone())
		_s0 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			out_loc,
			some_addr,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span.clone())
		self.cur = none_blk

		sent := self.c_int(16, span.clone())
		_s1 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			out_loc,
			sent,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span.clone())
		self.cur = done_blk

		addr := self.func.emit(
			self.cur,
			MOP_LOCAL_LOAD,
			TY_INT,
			out_loc,
			0,
			span.clone(),
		)
		return self.c_pointer(ty, addr, span)
	}

	if op == C_OP_BYTES_PTR or op == C_OP_LIST_PTR {
		is_ptr := if op == C_OP_LIST_PTR { 1.to_uint32() or 0 } else { 0.to_uint32() or 0 }
		raw := self.func.emit(
			self.cur,
			MOP_C_DATA_PTR,
			TY_INT,
			vals[0],
			is_ptr,
			span.clone(),
		)
		return self.c_pointer(ty, raw, span)
	}

	if op == C_OP_POINTER_TO or op == C_OP_CONST_POINTER_TO {
		val_ty := param_types[0]
		bytes := c_elem_size(hir, val_ty)
		slot_bytes := ((bytes + 15) / 16 * 16).to_uint32() or 16
		slot := self.func.emit(
			self.cur,
			MOP_C_SLOT,
			TY_INT,
			slot_bytes,
			0,
			span.clone(),
		)
		init_val := if op == C_OP_POINTER_TO {
			self.func.emit(self.cur, MOP_PTR_LOAD, val_ty, vals[0], 0, span.clone())
		} else {
			vals[0]
		}
		_st := self.func.emit(
			self.cur,
			MOP_C_STORE,
			TY_VOID,
			slot,
			init_val,
			span.clone(),
		)

		if op == C_OP_POINTER_TO {
			self.c_wb_dest.append(vals[0])
			self.c_wb_slot.append(slot)
			self.c_wb_ty.append(val_ty)
		}

		return self.c_pointer(ty, slot, span)
	}

	address := self.c_address(vals[0], span.clone())
	if op == C_OP_ADDRESS {
		return self.func.emit(self.cur, MOP_CAST, TY_UINT64, address, 0, span)
	}

	// A pointer and a function pointer are both one address word.
	if op == C_OP_CAST or op == C_OP_AS_CONST or op == C_OP_TO_FN {
		return self.c_pointer(ty, address, span)
	}

	if op == C_OP_EQUALS {
		other := self.c_address(vals[1], span.clone())
		return self.func.emit(self.cur, MOP_CMP_EQ, TY_BOOL, address, other, span)
	}

	if op == C_OP_READ and ty != TY_BOOL {
		return self.func.emit(self.cur, MOP_C_LOAD, ty, address, 0, span)
	}

	if op == C_OP_READ {
		// A C `bool` is a byte, and any byte but 0 is true: the byte is read and
		// compared, so a `Bool` stays 0 or 1.
		byte := self.func.emit(self.cur, MOP_C_LOAD, TY_UINT8, address, 0, span.clone())
		at := self.func.add_int(0)
		zero := self.func.emit(self.cur, MOP_ICONST, TY_UINT8, at, 0, span.clone())
		return self.func.emit(self.cur, MOP_CMP_NE, TY_BOOL, byte, zero, span)
	}

	if op == C_OP_WRITE {
		return self.func.emit(self.cur, MOP_C_STORE, TY_VOID, address, vals[1], span)
	}

	// `at`: the address `index` elements on, as C's `p + index`.
	pointee := hir.structs[struct_idx(param_types[0])].type_args[0]
	size := self.c_int(c_elem_size(hir, pointee), span.clone())
	offset := self.func.emit(
		self.cur,
		MOP_WRAP_MUL,
		TY_INT,
		vals[1],
		size,
		span.clone(),
	)
	moved := self.func.emit(
		self.cur,
		MOP_WRAP_ADD,
		TY_INT,
		address,
		offset,
		span.clone(),
	)
	return self.c_pointer(ty, moved, span)
}

fn var LowerFn.finish_c_writebacks(mark Int, move span Span) Void {
	if self.c_wb_dest.length() <= mark { return }

	for wi in mark..self.c_wb_dest.length() {
		dest := self.c_wb_dest[wi]
		slot := self.c_wb_slot[wi]
		vty := self.c_wb_ty[wi]
		var loaded UInt32 = 0

		if vty == TY_BOOL {
			byte := self.func.emit(
				self.cur,
				MOP_C_LOAD,
				TY_UINT8,
				slot,
				0,
				span.clone(),
			)
			at := self.func.add_int(0)
			zero := self.func.emit(self.cur, MOP_ICONST, TY_UINT8, at, 0, span.clone())
			loaded = self.func.emit(
				self.cur,
				MOP_CMP_NE,
				TY_BOOL,
				byte,
				zero,
				span.clone(),
			)
		} else {
			loaded = self.func.emit(self.cur, MOP_C_LOAD, vty, slot, 0, span.clone())
		}

		_st := self.func.emit(
			self.cur,
			MOP_PTR_STORE,
			TY_VOID,
			dest,
			loaded,
			span.clone(),
		)
	}

	while self.c_wb_dest.length() > mark {
		void self.c_wb_dest.pop()
		void self.c_wb_slot.pop()
		void self.c_wb_ty.pop()
	}
}

// The bytes a C value or C struct takes in C memory layout.
fn c_elem_size_align(hir HirModule, ty UInt32, var align Int) Int {
	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		sid := (ty - MIR_TY_STRUCT_BASE).to_int()

		if sid < hir.structs.length() and hir.structs[sid].is_c_struct {
			if hir.structs[sid].c_array_len > 0 {
				var ea = 1
				es := c_elem_size_align(hir, hir.structs[sid].c_array_elem, ea)
				align = ea
				return es * hir.structs[sid].c_array_len.to_int()
			}

			st := hir.structs[sid]
			var size = 0
			align = 1

			for ft in st.field_types {
				var fa = 1
				fs := c_elem_size_align(hir, ft, fa)

				if st.is_c_union {
					if fs > size { size = fs }
					if fa > align { align = fa }
				} else if st.is_c_packed {
					size += fs
				} else {
					size = (size + fa - 1) / fa * fa + fs
					if fa > align { align = fa }
				}
			}

			return if st.is_c_packed { size } else { (size + align - 1) / align * align }
		}
	}

	bytes := c_value_size(ty)
	align = bytes
	return bytes
}

fn hir_c_errno_inner(hir HirModule, ty UInt32) UInt32 {
	if not is_struct_ty(ty) { return 0 }

	st := hir.structs[struct_idx(ty)]
	if st.type_args.length() != 1 { return 0 }
	if (
		st.name.ends_with("__CErrno")
		or st.name.ends_with("__CLastError")
		or st.name.contains("__CErrno[")
		or st.name.contains("__CLastError[")
	) {
		return st.type_args[0]
	}

	return 0
}

fn hir_is_c_last_error(hir HirModule, ty UInt32) Bool {
	if not is_struct_ty(ty) { return false }

	st := hir.structs[struct_idx(ty)]
	return st.name.ends_with("__CLastError") or st.name.contains("__CLastError[")
}

fn is_hir_c_array(hir HirModule, ty UInt32) Bool {
	if ty < MIR_TY_STRUCT_BASE or ty >= MIR_TY_ENUM_BASE { return false }

	sid := (ty - MIR_TY_STRUCT_BASE).to_int()
	return sid < hir.structs.length() and hir.structs[sid].c_array_len > 0
}

fn var LowerFn.c_zeroed_slot(hir HirModule, ty UInt32, move span Span) UInt32 {
	bytes := c_elem_size(hir, ty)
	slot_bytes := ((bytes + 15) / 16 * 16).to_uint32() or 16
	slot := self.func.emit(self.cur, MOP_C_SLOT, TY_INT, slot_bytes, 0, span.clone())
	words := (bytes + 7) / 8
	zero := self.c_int(0, span.clone())

	for w in 0..words {
		off := self.c_int(w * 8, span.clone())
		addr := self.func.emit(self.cur, MOP_WRAP_ADD, TY_INT, slot, off, span.clone())
		_st := self.func.emit(self.cur, MOP_C_STORE, TY_VOID, addr, zero, span.clone())
	}

	return slot
}

fn var LowerFn.c_array_elem_addr(
	hir HirModule,
	slot,
	idx,
	elem_ty UInt32,
	move span Span,
) UInt32 {
	stride := self.c_int(c_elem_size(hir, elem_ty), span.clone())
	off := self.func.emit(self.cur, MOP_WRAP_MUL, TY_INT, idx, stride, span.clone())
	return self.func.emit(self.cur, MOP_WRAP_ADD, TY_INT, slot, off, span)
}

fn var LowerFn.c_array_bounds_check(idx UInt32, len Int, move span Span) Void {
	zero := self.c_int(0, span.clone())
	lim := self.c_int(len, span.clone())
	is_neg := self.func.emit(self.cur, MOP_CMP_LT, TY_BOOL, idx, zero, span.clone())
	is_hi := self.func.emit(self.cur, MOP_CMP_GE, TY_BOOL, idx, lim, span.clone())
	oob := self.func.emit(self.cur, MOP_OR, TY_BOOL, is_neg, is_hi, span.clone())
	fail_blk := self.func.new_block()
	ok_blk := self.func.new_block()
	bex := self.func.push_extra(fail_blk)
	_e := self.func.push_extra(ok_blk)
	self.func.terminate(self.cur, MOP_BRIF, oob, bex, span.clone())
	self.cur = fail_blk

	msg_idx := self.func.add_string("fixed-size C array index out of bounds")
	msg := self.func.emit(self.cur, MOP_SCONST, TY_STRING, msg_idx, 0, span.clone())
	pex := self.func.push_extra(1)
	_pa := self.func.push_extra(msg)
	_pc := self.func.emit(self.cur, MOP_CALL, TY_VOID, self.panic_fn, pex, span.clone())
	self.func.terminate(self.cur, MOP_JMP, ok_blk, 0, span)
	self.cur = ok_blk
}

fn c_elem_size(hir HirModule, ty UInt32) Int {
	var align = 1
	return c_elem_size_align(hir, ty, align)
}

// The bytes a C value takes in memory: a number's own width, one for `Bool`, a word
// for a `Ptr`/`Ptr?`.
fn c_value_size(ty UInt32) Int {
	if ty == TY_INT8 or ty == TY_UINT8 or ty == TY_BOOL { return 1 }
	if ty == TY_INT16 or ty == TY_UINT16 { return 2 }
	if ty == TY_INT32 or ty == TY_UINT32 or ty == TY_FLOAT32 { return 4 }

	return 8
}

fn var LowerFn.after_call(hir HirModule, node, result UInt32, move span Span) UInt32 {
	if not self.unwind_nodes.contains(
		node
	) or self.shared.unwinding_fns.length() < 5 { return result }

	set := self.func.emit(self.cur, MOP_UNWINDING, TY_BOOL, 0, 0, span.clone())
	go_on := self.func.new_block()

	// Inside `close_at_unwind`, a faulting close must still run `shield_out` and let
	// the outer unwind cascade close and drop every remaining live local.
	if self.unwind_close_cont != MIR_NONE {
		bex := self.func.push_extra(self.unwind_close_cont)
		_e := self.func.push_extra(go_on)
		self.func.terminate(self.cur, MOP_BRIF, set, bex, span.clone())
		self.cur = go_on
		return result
	}

	sites := (self.unwind_drops.get(node) or List[DropSite]()).clone()
	var cache_key = ""
	for pi in 0..self.pend_local.length() {
		cache_key += f"p{self.pend_local[pi]}:{self.pend_flag[pi]},"
	}

	for site in sites {
		cflag := if site.conditional { 1 } else { 0 }
		cache_key += f"s{site.local_id}:{cflag},"
	}

	cached := self.unwind_block_cache.get(cache_key)

	if cached != null {
		bex := self.func.push_extra(cached)
		_e := self.func.push_extra(go_on)
		self.func.terminate(self.cur, MOP_BRIF, set, bex, span.clone())
		self.cur = go_on
		return result
	}

	exit_blk := self.func.new_block()
	self.unwind_block_cache[cache_key] = exit_blk

	bex := self.func.push_extra(exit_blk)
	_e := self.func.push_extra(go_on)
	self.func.terminate(self.cur, MOP_BRIF, set, bex, span.clone())
	self.cur = exit_blk

	pause_fn := self.shared.unwinding_fns[1]
	resume_fn := self.shared.unwinding_fns[2]
	none_ex := self.func.push_extra(0)
	self.func.blocks[exit_blk.to_int()].leaves = true

	_p := self.func.emit(self.cur, MOP_CALL, TY_VOID, pause_fn, none_ex, span.clone())
	self.release_temps(hir, 0, 0, span.clone())
	for site in sites {
		self.close_at_unwind(hir, site, span.clone())
	}

	for site in sites {
		lid := site.local_id
		if not self.drops_enabled or lid.to_int() >= self.func.local_types.length() { continue }

		lty := self.func.local_types[lid.to_int()]
		fid := if site.conditional {
			self.drop_flags.get(lid) or MIR_NONE
		} else {
			MIR_NONE
		}

		if type_has_close(hir, self.shared.close_fns, lty, 0) {
			if not self.unwind_closes.contains(
				lid
			) { continue }
			if hir_type_fully_moved_by_close(hir, self.shared.close_fns, lty, 0) { continue }

			if fid != MIR_NONE {
				flag_v := self.func.emit(
					self.cur,
					MOP_LOCAL_LOAD,
					TY_BOOL,
					fid,
					0,
					span.clone(),
				)
				drop_blk := self.func.new_block()
				skip_blk := self.func.new_block()
				dbex := self.func.push_extra(drop_blk)
				_de := self.func.push_extra(skip_blk)
				self.func.terminate(self.cur, MOP_BRIF, flag_v, dbex, span.clone())
				self.cur = drop_blk
				self.emit_unclosed_drop_local(hir, lty, lid, span.clone(), 0)
				self.func.terminate(self.cur, MOP_JMP, skip_blk, 0, span.clone())
				self.cur = skip_blk
			} else {
				self.emit_unclosed_drop_local(hir, lty, lid, span.clone(), 0)
			}

			continue
		}

		if self.err_only_locals.contains(lid) {
			self.emit_drop_result_err_only(hir, lty, lid, fid, span.clone())
			continue
		}

		_d := self.func.emit(self.cur, MOP_DROP, lty, lid, fid, span.clone())
	}

	_r := self.func.emit(self.cur, MOP_CALL, TY_VOID, resume_fn, none_ex, span.clone())
	ret_ty := self.func.ret_type

	if ret_ty == TY_VOID {
		self.func.terminate(self.cur, MOP_RET, MIR_NONE, 0, span.clone())
	} else {
		unset := self.func.add_local(ret_ty)
		undef := self.func.emit(
			self.cur,
			MOP_LOCAL_LOAD,
			ret_ty,
			unset,
			0,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_RET, undef, 0, span.clone())
	}

	self.cur = go_on
	return result
}

// Closes the resource `site` names, if it is one, as the end of its scope would, with
// the cancel shielded so the close itself runs to its end; a local that may have moved
// is closed only when its flag says it is still live.
fn var LowerFn.close_at_unwind(hir HirModule, site DropSite, move span Span) Void {
	stmt := self.unwind_closes.get(site.local_id)
	lid_i := site.local_id.to_int()
	has_temp_close := (
		stmt == null
		and lid_i < self.func.local_types.length()
		and type_has_close(
			hir,
			self.shared.close_fns,
			self.func.local_types[lid_i],
			0,
		)
	)
	if stmt == null and not has_temp_close { return }

	shield_in := self.shared.unwinding_fns[3]
	shield_out := self.shared.unwinding_fns[4]
	none_ex := self.func.push_extra(0)
	run_blk := self.func.new_block()
	shield_out_blk := self.func.new_block()
	done_blk := self.func.new_block()
	flag := if site.conditional {
		self.drop_flags.get(site.local_id) or MIR_NONE
	} else {
		MIR_NONE
	}

	if flag == MIR_NONE {
		self.func.terminate(self.cur, MOP_JMP, run_blk, 0, span.clone())
	} else {
		live := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_BOOL, flag, 0, span.clone())
		bex := self.func.push_extra(run_blk)
		_e := self.func.push_extra(done_blk)
		self.func.terminate(self.cur, MOP_BRIF, live, bex, span.clone())
	}

	self.cur = run_blk

	_i := self.func.emit(self.cur, MOP_CALL, TY_VOID, shield_in, none_ex, span.clone())
	prev_cont := self.unwind_close_cont
	self.unwind_close_cont = shield_out_blk

	if stmt != null {
		self.lower_stmt(hir, stmt)
	} else {
		self.emit_close_temp(
			hir,
			self.func.local_types[lid_i],
			site.local_id,
			span.clone(),
			0,
		)
	}

	self.unwind_close_cont = prev_cont
	if not self.func.is_terminated(self.cur) {
		self.func.terminate(self.cur, MOP_JMP, shield_out_blk, 0, span.clone())
	}
	self.cur = shield_out_blk

	_o := self.func.emit(self.cur, MOP_CALL, TY_VOID, shield_out, none_ex, span.clone())
	self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span)
	self.cur = done_blk
}

fn LowerFn.place_root(place UInt32) UInt32 {
	var at = place

	while at.to_int() < self.place_parent.length() {
		p := self.place_parent[at.to_int()]
		if p == PLACE_NONE { break }

		at = p
	}

	return at
}

fn LowerFn.drop_flag_for(place UInt32) UInt32? {
	var at = place

	while at != PLACE_NONE {
		fid := self.drop_flags.get(at)
		if fid != null { return fid }
		if at.to_int() >= self.place_parent.length() { break }

		at = self.place_parent[at.to_int()]
	}

	return null
}

fn LowerFn.place_of_expr(hir HirModule, node UInt32) UInt32? {
	if node == HIR_NONE { return null }

	tag := hir.tag(node)
	if tag == HK_LOCAL_GET or tag == HK_LOCAL_ADDR {
		return hir.lhs(node)
	}
	if tag == HK_NULLABLE_UNWRAP or tag == HK_RES_UNWRAP_OK or tag == HK_RES_UNWRAP_ERR {
		return self.place_of_expr(hir, hir.lhs(node))
	}

	if tag == HK_FIELD_GET or tag == HK_FIELD_ADDR or tag == HK_ENUM_FIELD {
		base := self.place_of_expr(hir, hir.lhs(node))
		if base == null { return null }

		return self.place_child_map.get(place_child_key(base, hir.rhs(node)))
	}

	return null
}

fn var LowerFn.set_drop_flag(local_id UInt32, live Bool, move span Span) Void {
	fid := self.drop_flags.get(local_id)
	if fid == null { return }

	b := self.func.emit(
		self.cur,
		MOP_BCONST,
		TY_BOOL,
		if live { 1 } else { 0 },
		0,
		span.clone(),
	)
	_s := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, fid, b, span)
}

fn var LowerFn.set_place_flags(place UInt32, live Bool, move span Span) Void {
	self.set_drop_flag(place, live, span.clone())

	idx := place.to_int()
	if idx >= self.place_children.length() { return }

	children := self.place_children[idx].clone()
	for child in children {
		self.set_place_flags(child, live, span.clone())
	}
}

fn var LowerFn.clear_move_flag(hir HirModule, node UInt32, move span Span) Void {
	if not self.move_nodes.contains(
		node
	) { return }

	target := self.move_targets.get(node)

	if target != null {
		self.set_place_flags(target, false, span)
		return
	}

	place := self.place_of_expr(hir, node)
	if place != null {
		self.set_place_flags(place, false, span)
	}
}

fn var LowerFn.defer_overwrite_close(ty, tmp, fid UInt32, move span Span) Void {
	flag := self.func.add_local(TY_BOOL)
	self.deferred_init_flags.append(flag)

	val := if fid != MIR_NONE {
		self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_BOOL, fid, 0, span.clone())
	} else {
		self.func.emit(self.cur, MOP_BCONST, TY_BOOL, 1, 0, span.clone())
	}
	_sf := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, flag, val, span)
	top := self.deferred_scopes.length() - 1
	self.deferred_scopes[top].append(
		DeferredClose(tmp, ty, flag, self.max_declared_lid)
	)
}

fn var LowerFn.emit_deferred_close(
	hir HirModule,
	dc DeferredClose,
	move span Span,
) Void {
	self.emit_guarded_close_temp(hir, dc.ty, dc.loc, dc.flag, span.clone())

	z := self.func.emit(self.cur, MOP_BCONST, TY_BOOL, 0, 0, span.clone())
	_cl := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, dc.flag, z, span)
}

fn var LowerFn.drain_top_deferred(
	hir HirModule,
	min_after_lid UInt32,
	move span Span,
) Void {
	if self.deferred_scopes.is_empty() { return }

	top := self.deferred_scopes.length() - 1

	while not self.deferred_scopes[top].is_empty() {
		last := self.deferred_scopes[top].length() - 1
		if self.deferred_scopes[top][last].after_lid < min_after_lid { break }

		dc := self.deferred_scopes[top].pop() or DeferredClose(0, 0, 0, 0)
		self.emit_deferred_close(hir, dc, span.clone())
	}
}

fn var LowerFn.drain_deferred_down_to(
	hir HirModule,
	min_depth Int,
	move span Span,
) Void {
	var si = self.deferred_scopes.length() - 1

	while si >= min_depth {
		var di = self.deferred_scopes[si].length() - 1

		while di >= 0 {
			dc := self.deferred_scopes[si][di]
			self.emit_deferred_close(hir, dc, span.clone())
			di -= 1
		}

		si -= 1
	}
}

fn var LowerFn.emit_field_drop(
	hir HirModule,
	site DropSite,
	move span Span,
	is_overwrite,
	run_closes Bool = false,
) Void {
	var chain = List[UInt32]()
	var at = site.local_id

	while at.to_int() < self.place_parent.length() {
		p := self.place_parent[at.to_int()]
		if p == PLACE_NONE { break }

		chain.append(self.place_field[at.to_int()])
		at = p
	}

	root := at
	if root.to_int() >= self.func.local_types.length() { return }

	fid := if site.conditional {
		self.drop_flag_for(site.local_id) or MIR_NONE
	} else {
		MIR_NONE
	}
	var done_blk = MIR_NONE

	if fid != MIR_NONE {
		fv := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_BOOL, fid, 0, span.clone())
		run_blk := self.func.new_block()
		done_blk = self.func.new_block()

		bex := self.func.push_extra(run_blk)
		_e := self.func.push_extra(done_blk)
		self.func.terminate(self.cur, MOP_BRIF, fv, bex, span.clone())
		self.cur = run_blk
	}

	var cur_ty = self.func.local_types[root.to_int()]
	var cur_v = self.func.emit(self.cur, MOP_LOCAL_LOAD, cur_ty, root, 0, span.clone())
	var null_dones = List[UInt32]()
	var ci = chain.length() - 1
	var ok = true

	while ci >= 0 {
		if is_nullable_ty(cur_ty) {
			has := self.func.emit(
				self.cur,
				MOP_IS_NOT_NULL,
				TY_BOOL,
				cur_v,
				0,
				span.clone(),
			)
			some_blk := self.func.new_block()
			nd := self.func.new_block()
			nex := self.func.push_extra(some_blk)
			_ne := self.func.push_extra(nd)
			self.func.terminate(self.cur, MOP_BRIF, has, nex, span.clone())
			self.cur = some_blk

			inner := nullable_inner(cur_ty)
			cur_v = self.func.emit(
				self.cur,
				MOP_NULLABLE_UNWRAP,
				inner,
				cur_v,
				0,
				span.clone(),
			)
			cur_ty = inner
			null_dones.append(nd)
		}

		if not is_struct_ty(cur_ty) {
			ok = false
			break
		}

		fi := chain[ci]
		sid := struct_idx(cur_ty)

		if fi.to_int() >= hir.structs[sid].field_types.length() {
			ok = false
			break
		}

		fty := hir.structs[sid].field_types[fi.to_int()]
		cur_v = self.func.emit(self.cur, MOP_FIELD_GET, fty, cur_v, fi, span.clone())
		cur_ty = fty
		ci -= 1
	}

	if ok {
		tmp := self.func.add_local(cur_ty)
		_st := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			tmp,
			cur_v,
			span.clone(),
		)

		if run_closes and type_has_close(hir, self.shared.close_fns, cur_ty, 0) {
			if is_overwrite and not self.deferred_scopes.is_empty() {
				self.defer_overwrite_close(cur_ty, tmp, MIR_NONE, span.clone())
			} else {
				self.emit_close_temp(hir, cur_ty, tmp, span.clone(), 0)
			}
		} else {
			_dr := self.func.emit(
				self.cur,
				MOP_DROP,
				cur_ty,
				tmp,
				MIR_NONE,
				span.clone(),
			)
		}
	}

	var ni = null_dones.length() - 1

	while ni >= 0 {
		nd := null_dones[ni]
		if not self.func.is_terminated(self.cur) {
			self.func.terminate(self.cur, MOP_JMP, nd, 0, span.clone())
		}
		self.cur = nd
		ni -= 1
	}

	if done_blk != MIR_NONE {
		if not self.func.is_terminated(self.cur) {
			self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span)
		}
		self.cur = done_blk
	}
}

fn var LowerFn.emit_guarded_close_temp(
	hir HirModule,
	ty,
	loc,
	fid UInt32,
	move span Span,
) Void {
	if fid == MIR_NONE {
		self.emit_close_temp(hir, ty, loc, span, 0)
		return
	}

	run_blk := self.func.new_block()
	done_blk := self.func.new_block()
	live := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_BOOL, fid, 0, span.clone())
	bex := self.func.push_extra(run_blk)
	_e := self.func.push_extra(done_blk)
	self.func.terminate(self.cur, MOP_BRIF, live, bex, span.clone())
	self.cur = run_blk

	f0 := self.func.emit(self.cur, MOP_BCONST, TY_BOOL, 0, 0, span.clone())
	_cf := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, fid, f0, span.clone())
	self.emit_close_temp(hir, ty, loc, span.clone(), 0)
	if not self.func.is_terminated(self.cur) {
		self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span)
	}
	self.cur = done_blk
}

fn var LowerFn.emit_drops_for(
	hir HirModule,
	node UInt32,
	is_overwrite Bool,
	move span Span,
	run_closes Bool = false,
) Void {
	if not self.drops_enabled { return }

	sites := if is_overwrite {
		self.overwrite_drops.get(node)
	} else {
		self.exit_drops.get(node)
	}
	if sites == null { return }

	// The arms of a `match` drop and close what they bind (`emit_arm_drops`), so the
	// match's own exit does it for no one else.
	bound := if hir.tag(node) == HK_MATCH and not is_overwrite {
		match_bound_locals(hir, node)
	} else {
		Set[UInt32]()
	}
	prev_records := self.records_close_errors
	self.records_close_errors = not is_overwrite

	for site in sites {
		if bound.contains(site.local_id) { continue }

		self.emit_drop_site(
			hir,
			site,
			is_overwrite,
			span.clone(),
			run_closes: run_closes,
		)
	}

	self.records_close_errors = prev_records
}

// The locals the patterns of the arms of `match` `node` bind.
fn match_bound_locals(hir HirModule, node UInt32) Set[UInt32] {
	var bound = Set[UInt32]()
	ex := hir.rhs(node).to_int()
	arm_count := hir.extra[ex].to_int()
	var at = ex + 1

	for _arm in 0..arm_count {
		bc := hir.extra[at + 2].to_int()
		for bi in 0..bc {
			bound.add(hir.extra[at + 3 + bi * 2])
		}
		at += 4 + bc * 2
	}

	return bound
}

fn var LowerFn.emit_drop_site(
	hir HirModule,
	site DropSite,
	is_overwrite Bool,
	move span Span,
	run_closes Bool = false,
) Void {
	lid := site.local_id
	is_field := (
		lid.to_int() < self.place_parent.length()
		and self.place_parent[lid.to_int()] != PLACE_NONE
	)

	if is_field {
		self.emit_field_drop(
			hir,
			site,
			span,
			is_overwrite: is_overwrite,
			run_closes: run_closes,
		)
		return
	}

	if lid.to_int() >= self.func.local_types.length() { return }

	lty := self.func.local_types[lid.to_int()]
	fid := if site.conditional {
		self.drop_flag_for(lid) or MIR_NONE
	} else {
		MIR_NONE
	}

	if self.err_only_locals.contains(lid) {
		self.emit_drop_result_err_only(hir, lty, lid, fid, span)
		return
	}

	if (
		(
			run_closes
			or (not is_overwrite and not self.closed_locals.contains(lid))
		)
		and type_has_close(hir, self.shared.close_fns, lty, 0)
	) {
		cfid := self.shared.close_fns.get(lty)

		if cfid == null or hir.funcs[cfid.to_int()].name != self.func.name {
			self.emit_guarded_close_temp(hir, lty, lid, fid, span)
			return
		}

		if lty >= MIR_TY_STRUCT_BASE and lty < MIR_TY_ENUM_BASE {
			if fid == MIR_NONE {
				self.emit_close_struct_temp(hir, lty, lid, span, 0)
			} else {
				run_blk := self.func.new_block()
				done_blk := self.func.new_block()
				live := self.func.emit(
					self.cur,
					MOP_LOCAL_LOAD,
					TY_BOOL,
					fid,
					0,
					span.clone(),
				)
				bex := self.func.push_extra(run_blk)
				_e := self.func.push_extra(done_blk)
				self.func.terminate(self.cur, MOP_BRIF, live, bex, span.clone())
				self.cur = run_blk

				f0 := self.func.emit(self.cur, MOP_BCONST, TY_BOOL, 0, 0, span.clone())
				_cf := self.func.emit(
					self.cur,
					MOP_LOCAL_STORE,
					TY_VOID,
					fid,
					f0,
					span.clone(),
				)
				self.emit_close_struct_temp(hir, lty, lid, span.clone(), 0)
				if not self.func.is_terminated(self.cur) {
					self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span.clone())
				}
				self.cur = done_blk
			}

			return
		}
	}

	self.emit_local_drop(hir, lty, lid, fid, span)
}

// Emits the drop for local `lid` of type `lty` (guarded by `fid` when not `MIR_NONE`).
// When an HIR scope close already ran for `lid`, any `fn move T.close()` resource
// inside
// `lty` (directly or nested in structs, nullables, results, lists, or enums) was already
// consumed and dropped by `close()` and must not be dropped a second time.
fn var LowerFn.emit_local_drop(
	hir HirModule,
	lty,
	lid,
	fid UInt32,
	move span Span,
) Void {
	if (
		self.closed_locals.contains(lid)
		and hir_type_has_move_close(hir, self.shared.close_fns, lty, 0)
	) {
		if hir_type_fully_moved_by_close(hir, self.shared.close_fns, lty, 0) {
			return
		}

		var done_blk UInt32 = MIR_NONE

		if fid != MIR_NONE {
			fv := self.func.emit(
				self.cur,
				MOP_LOCAL_LOAD,
				TY_BOOL,
				fid,
				0,
				span.clone(),
			)
			run_blk := self.func.new_block()
			done_blk = self.func.new_block()

			fex := self.func.push_extra(run_blk)
			_fe := self.func.push_extra(done_blk)
			self.func.terminate(self.cur, MOP_BRIF, fv, fex, span.clone())
			self.cur = run_blk
		}

		self.emit_unclosed_drop_local(hir, lty, lid, span.clone(), 0)

		if done_blk != MIR_NONE {
			if not self.func.is_terminated(self.cur) {
				self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span)
			}
			self.cur = done_blk
		}

		return
	}

	_d := self.func.emit(self.cur, MOP_DROP, lty, lid, fid, span)
}

// Drops only the owned storage of `loc` (of type `ty`) that was NOT already consumed by
// an HIR `fn move T.close()` scope-close pass.
fn var LowerFn.emit_unclosed_drop_local(
	hir HirModule,
	ty,
	loc UInt32,
	move span Span,
	depth Int,
) Void {
	if depth >= 8 { return }
	if hir_type_fully_moved_by_close(hir, self.shared.close_fns, ty, 0) { return }

	if not hir_type_has_move_close(hir, self.shared.close_fns, ty, 0) {
		_d := self.func.emit(self.cur, MOP_DROP, ty, loc, MIR_NONE, span)
		return
	}

	if is_struct_ty(ty) {
		sid := struct_idx(ty)
		if sid >= hir.structs.length() { return }

		s := hir.structs[sid]
		if s.is_iface { return }

		var fi = s.field_types.length() - 1

		while fi >= 0 {
			if (
				(fi < s.field_is_ptr.length() and s.field_is_ptr[fi])
				or (
					fi < s.field_borrows.length()
					and s.field_borrows[fi]
				)
			) {
				fi -= 1
				continue
			}

			ft := s.field_types[fi]

			if not hir_type_fully_moved_by_close(hir, self.shared.close_fns, ft, 0) {
				sv := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
				fv := self.func.emit(
					self.cur,
					MOP_FIELD_GET,
					ft,
					sv,
					fi.to_uint32() or 0,
					span.clone(),
				)
				floc := self.func.add_local(ft)
				_fs := self.func.emit(
					self.cur,
					MOP_LOCAL_STORE,
					TY_VOID,
					floc,
					fv,
					span.clone(),
				)
				self.emit_unclosed_drop_local(hir, ft, floc, span.clone(), depth + 1)
			}

			fi -= 1
		}

		return
	}

	if is_nullable_ty(ty) {
		inner := nullable_inner(ty)
		nv := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
		has := self.func.emit(self.cur, MOP_IS_NOT_NULL, TY_BOOL, nv, 0, span.clone())
		some_blk := self.func.new_block()
		done_blk := self.func.new_block()
		bex := self.func.push_extra(some_blk)
		_e := self.func.push_extra(done_blk)
		self.func.terminate(self.cur, MOP_BRIF, has, bex, span.clone())
		self.cur = some_blk

		unw := self.func.emit(self.cur, MOP_NULLABLE_UNWRAP, inner, nv, 0, span.clone())
		uloc := self.func.add_local(inner)
		_us := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			uloc,
			unw,
			span.clone(),
		)
		self.emit_unclosed_drop_local(hir, inner, uloc, span.clone(), depth + 1)
		if not self.func.is_terminated(self.cur) {
			self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span)
		}
		self.cur = done_blk
		return
	}

	if mir_is_result(ty) {
		ri := (ty - MIR_TY_RESULT_BASE).to_int()
		if ri >= hir.result_oks.length() { return }

		ok_ty := hir.result_oks[ri]
		err_ty := hir.result_errs[ri]
		rv := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
		is_ok := self.func.emit(self.cur, MOP_RES_IS_OK, TY_BOOL, rv, 0, span.clone())
		ok_blk := self.func.new_block()
		err_blk := self.func.new_block()
		done_blk := self.func.new_block()
		bex := self.func.push_extra(ok_blk)
		_ee := self.func.push_extra(err_blk)
		self.func.terminate(self.cur, MOP_BRIF, is_ok, bex, span.clone())
		self.cur = ok_blk

		if not hir_type_fully_moved_by_close(hir, self.shared.close_fns, ok_ty, 0) {
			uok := self.func.emit(
				self.cur,
				MOP_RES_UNWRAP_OK,
				ok_ty,
				rv,
				0,
				span.clone(),
			)
			oloc := self.func.add_local(ok_ty)
			_os := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				oloc,
				uok,
				span.clone(),
			)
			self.emit_unclosed_drop_local(hir, ok_ty, oloc, span.clone(), depth + 1)
		}

		if not self.func.is_terminated(self.cur) {
			self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span.clone())
		}
		self.cur = err_blk

		ev := self.func.emit(self.cur, MOP_RES_UNWRAP_ERR, err_ty, rv, 0, span.clone())
		eloc := self.func.add_local(err_ty)
		_es := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			eloc,
			ev,
			span.clone(),
		)
		_ed := self.func.emit(self.cur, MOP_DROP, err_ty, eloc, MIR_NONE, span.clone())
		if not self.func.is_terminated(self.cur) {
			self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span)
		}
		self.cur = done_blk
		return
	}

	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		li := (ty - MIR_TY_LIST_BASE).to_int()
		if li >= hir.list_elems.length() { return }

		et := hir.list_elems[li]

		if not hir_type_fully_moved_by_close(hir, self.shared.close_fns, et, 0) {
			idx_loc := self.func.add_local(TY_INT)
			z_idx := self.func.add_int(0)
			z_val := self.func.emit(
				self.cur,
				MOP_ICONST,
				TY_INT,
				z_idx,
				0,
				span.clone(),
			)
			_si := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				idx_loc,
				z_val,
				span.clone(),
			)
			lv0 := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
			len_v := self.func.emit(
				self.cur,
				MOP_LIST_LEN,
				TY_INT,
				lv0,
				0,
				span.clone(),
			)
			head_blk := self.func.new_block()
			body_blk := self.func.new_block()
			done_blk := self.func.new_block()
			self.func.terminate(self.cur, MOP_JMP, head_blk, 0, span.clone())
			self.cur = head_blk

			iv := self.func.emit(
				self.cur,
				MOP_LOCAL_LOAD,
				TY_INT,
				idx_loc,
				0,
				span.clone(),
			)
			cond := self.func.emit(
				self.cur,
				MOP_CMP_LT,
				TY_BOOL,
				iv,
				len_v,
				span.clone(),
			)
			bex := self.func.push_extra(body_blk)
			_e := self.func.push_extra(done_blk)
			self.func.terminate(self.cur, MOP_BRIF, cond, bex, span.clone())
			self.cur = body_blk

			lv_b := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
			iv_b := self.func.emit(
				self.cur,
				MOP_LOCAL_LOAD,
				TY_INT,
				idx_loc,
				0,
				span.clone(),
			)
			ev := self.func.emit(self.cur, MOP_LIST_GET, et, lv_b, iv_b, span.clone())
			eloc := self.func.add_local(et)
			_se := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				eloc,
				ev,
				span.clone(),
			)
			self.emit_unclosed_drop_local(hir, et, eloc, span.clone(), depth + 1)

			one_idx := self.func.add_int(1)
			one_v := self.func.emit(
				self.cur,
				MOP_ICONST,
				TY_INT,
				one_idx,
				0,
				span.clone(),
			)
			iv_n := self.func.emit(
				self.cur,
				MOP_LOCAL_LOAD,
				TY_INT,
				idx_loc,
				0,
				span.clone(),
			)
			nxt := self.func.emit(
				self.cur,
				MOP_ADD_CHK,
				TY_INT,
				iv_n,
				one_v,
				span.clone(),
			)
			_sn := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				idx_loc,
				nxt,
				span.clone(),
			)
			self.func.terminate(self.cur, MOP_JMP, head_blk, 0, span.clone())
			self.cur = done_blk
		}

		lp := self.func.emit(self.cur, MOP_LOCAL_ADDR, TY_INT, loc, 0, span.clone())
		_fr := self.func.emit(self.cur, MOP_LIST_FREE_RAW, TY_VOID, lp, 0, span)
		return
	}

	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_RESULT_BASE {
		mi := (ty - MIR_TY_MAP_BASE).to_int()
		if mi >= hir.map_vals.length() { return }

		vt := hir.map_vals[mi]
		vlty := find_list_ty(hir, vt)

		if vlty == TY_VOID {
			_d := self.func.emit(self.cur, MOP_DROP, ty, loc, MIR_NONE, span)
			return
		}

		mp := self.func.emit(self.cur, MOP_LOCAL_ADDR, ty, loc, 0, span.clone())
		taken := self.func.emit(self.cur, MOP_MAP_CLEAR, vlty, mp, 0, span.clone())
		tk_loc := self.func.add_local(vlty)
		_st := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			tk_loc,
			taken,
			span.clone(),
		)
		self.emit_unclosed_drop_local(hir, vlty, tk_loc, span, depth + 1)
		return
	}

	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		eid := (ty - MIR_TY_ENUM_BASE).to_int()
		if eid >= hir.enums.length() { return }

		en := hir.enums[eid]

		for cidx in 0..en.case_field_types.length() {
			cfts := en.case_field_types[cidx]
			var any_unclosed = false

			for ft in cfts {
				if not hir_type_fully_moved_by_close(hir, self.shared.close_fns, ft, 0) {
					any_unclosed = true
					break
				}
			}

			if not any_unclosed { continue }

			ev0 := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
			tag_v := self.func.emit(
				self.cur,
				MOP_ENUM_TAG,
				TY_INT,
				ev0,
				0,
				span.clone(),
			)
			c_idx := self.func.add_int(cidx)
			c_val := self.func.emit(
				self.cur,
				MOP_ICONST,
				TY_INT,
				c_idx,
				0,
				span.clone(),
			)
			eq := self.func.emit(
				self.cur,
				MOP_CMP_EQ,
				TY_BOOL,
				tag_v,
				c_val,
				span.clone(),
			)
			arm_blk := self.func.new_block()
			next_blk := self.func.new_block()
			bex := self.func.push_extra(arm_blk)
			_e := self.func.push_extra(next_blk)
			self.func.terminate(self.cur, MOP_BRIF, eq, bex, span.clone())
			self.cur = arm_blk

			var fi = cfts.length() - 1

			while fi >= 0 {
				ft := cfts[fi]

				if not hir_type_fully_moved_by_close(hir, self.shared.close_fns, ft, 0) {
					ev1 := self.func.emit(
						self.cur,
						MOP_LOCAL_LOAD,
						ty,
						loc,
						0,
						span.clone(),
					)
					ef := self.func.emit(
						self.cur,
						MOP_ENUM_FIELD,
						ft,
						ev1,
						en.case_flat_offsets[cidx] + (
							fi.to_uint32()
							or 0
						),
						span.clone(),
					)
					floc := self.func.add_local(ft)
					_fs := self.func.emit(
						self.cur,
						MOP_LOCAL_STORE,
						TY_VOID,
						floc,
						ef,
						span.clone(),
					)
					self.emit_unclosed_drop_local(
						hir,
						ft,
						floc,
						span.clone(),
						depth + 1,
					)
				}

				fi -= 1
			}

			if not self.func.is_terminated(self.cur) {
				self.func.terminate(self.cur, MOP_JMP, next_blk, 0, span.clone())
			}
			self.cur = next_blk
		}

		return
	}

	_d := self.func.emit(self.cur, MOP_DROP, ty, loc, MIR_NONE, span)
}

fn var LowerFn.emit_arm_drops(
	hir HirModule,
	node UInt32,
	lids List[UInt32],
	move span Span,
) Void {
	if not self.drops_enabled or lids.is_empty() { return }

	sites := self.exit_drops.get(node)
	if sites == null { return }

	for site in sites.clone() {
		lid := site.local_id
		if not lids.contains(
			lid
		) { continue }
		if lid.to_int() >= self.func.local_types.length() { continue }

		lty := self.func.local_types[lid.to_int()]
		fid := if site.conditional {
			self.drop_flags.get(lid) or MIR_NONE
		} else {
			MIR_NONE
		}
		self.emit_local_drop(hir, lty, lid, fid, span.clone())
	}
}

fn var LowerFn.emit_close_drops(hir HirModule, node UInt32, move span Span) Void {
	if not self.drops_enabled { return }

	lids := hir.close_drops.get(node)
	if lids == null { return }

	for lid in lids {
		if lid.to_int() >= self.func.local_types.length() { continue }

		_d := self.func.emit(
			self.cur,
			MOP_DROP,
			self.func.local_types[lid.to_int()],
			lid,
			MIR_NONE,
			span.clone(),
		)
	}
}

FOR_SPLIT Int := 0
FOR_LINES Int := 1
FOR_CHARS Int := 2

// The text a `for` over `text.chars()` reads in place, or HIR_NONE when the source is
// anything else.
fn var LowerFn.chars_receiver(hir HirModule, iter_h UInt32) UInt32 {
	if hir.tag(iter_h) != HK_CALL { return HIR_NONE }
	if hir.funcs[hir.lhs(iter_h).to_int()].name != "msrt_string_chars" { return HIR_NONE }

	return hir.extra[hir.rhs(iter_h).to_int() + 1]
}

// `for piece in text.split(sep) { body }` visits the pieces by byte offset, so no list is
// built: each step asks the runtime for the piece that starts at `at`, a view of `text`,
// and moves `at` past it and its separator. An empty separator cuts after each scalar
// and ends at the end of the text; any other separator also yields the piece after the
// last separator, which may be empty
// (design/wiki/compiler/a-read-only-split-needs-no-heap-list.md).
fn var LowerFn.lower_for_split(
	hir HirModule,
	vid,
	text_h,
	sep_h,
	body_h UInt32,
	kind Int,
	span Span,
) Void {
	lines := kind == FOR_LINES
	chars := kind == FOR_CHARS
	text_v := self.lower_expr(hir, text_h)

	// `lines()` ends a line at a line feed, with a terminator of one or two bytes, so
	// the runtime says where the next line starts; `chars()` steps by the scalar's
	// width. A walk with no separator (`chars`, `lines`) reads the text in its place.
	sep_v := if lines or chars {
		text_v
	} else {
		self.lower_expr(hir, sep_h)
	}
	text_loc := self.func.add_local(TY_STRING)
	sep_loc := self.func.add_local(TY_STRING)
	len_loc := self.func.add_local(TY_INT)
	step_loc := self.func.add_local(TY_INT)
	more_loc := self.func.add_local(TY_BOOL)
	at_loc := self.func.add_local(TY_INT)
	piece_len_loc := self.func.add_local(TY_INT)
	_st := self.func.emit(
		self.cur,
		MOP_LOCAL_STORE,
		TY_VOID,
		text_loc,
		text_v,
		span.clone(),
	)
	_ss := self.func.emit(
		self.cur,
		MOP_LOCAL_STORE,
		TY_VOID,
		sep_loc,
		sep_v,
		span.clone(),
	)
	len_v := self.func.emit(self.cur, MOP_STR_LEN, TY_INT, text_v, 0, span.clone())
	_sl := self.func.emit(
		self.cur,
		MOP_LOCAL_STORE,
		TY_VOID,
		len_loc,
		len_v,
		span.clone(),
	)
	sep_len := self.func.emit(self.cur, MOP_STR_LEN, TY_INT, sep_v, 0, span.clone())
	_sp := self.func.emit(
		self.cur,
		MOP_LOCAL_STORE,
		TY_VOID,
		step_loc,
		sep_len,
		span.clone(),
	)
	z_idx := self.func.add_int(0)
	zero := self.func.emit(self.cur, MOP_ICONST, TY_INT, z_idx, 0, span.clone())
	more_v := if lines or chars {
		self.func.emit(self.cur, MOP_BCONST, TY_BOOL, 0, 0, span.clone())
	} else {
		self.func.emit(self.cur, MOP_CMP_GT, TY_BOOL, sep_len, zero, span.clone())
	}
	_sm := self.func.emit(
		self.cur,
		MOP_LOCAL_STORE,
		TY_VOID,
		more_loc,
		more_v,
		span.clone(),
	)
	_sa := self.func.emit(
		self.cur,
		MOP_LOCAL_STORE,
		TY_VOID,
		at_loc,
		zero,
		span.clone(),
	)
	head := self.func.new_block()
	body := self.func.new_block()
	step := self.func.new_block()
	exit := self.func.new_block()
	self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
	self.cur = head

	// More pieces while `at` is inside the text, or at its end after a nonempty
	// separator.
	at := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, at_loc, 0, span.clone())
	len_h := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, len_loc, 0, span.clone())
	inside := self.func.emit(self.cur, MOP_CMP_LT, TY_BOOL, at, len_h, span.clone())
	at_end := self.func.emit(self.cur, MOP_CMP_EQ, TY_BOOL, at, len_h, span.clone())
	more := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_BOOL, more_loc, 0, span.clone())
	last := self.func.emit(self.cur, MOP_AND, TY_BOOL, at_end, more, span.clone())
	cond := self.func.emit(self.cur, MOP_OR, TY_BOOL, inside, last, span.clone())
	bex := self.func.push_extra(body)
	_b2 := self.func.push_extra(exit)
	self.func.terminate(self.cur, MOP_BRIF, cond, bex, span.clone())
	self.cur = body

	tv := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_STRING, text_loc, 0, span.clone())
	sv := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_STRING, sep_loc, 0, span.clone())
	at_b := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, at_loc, 0, span.clone())
	ex := self.func.push_extra(sv)
	_e := self.func.push_extra(at_b)
	var piece UInt32 = 0

	if chars {
		piece = self.func.emit(
			self.cur,
			MOP_STR_SCALAR_TEXT,
			TY_STRING,
			tv,
			at_b,
			span.clone(),
		)
	} else if lines {
		next_addr := self.func.emit(
			self.cur,
			MOP_LOCAL_ADDR,
			TY_INT,
			step_loc,
			0,
			span.clone(),
		)
		lex := self.func.push_extra(at_b)
		_n := self.func.push_extra(next_addr)
		piece = self.func.emit(
			self.cur,
			MOP_STR_LINE_AT,
			TY_STRING,
			tv,
			lex,
			span.clone(),
		)
	} else {
		piece = self.func.emit(
			self.cur,
			MOP_STR_SPLIT_AT,
			TY_STRING,
			tv,
			ex,
			span.clone(),
		)
	}

	_sv := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, vid, piece, span.clone())
	plen := self.func.emit(self.cur, MOP_STR_LEN, TY_INT, piece, 0, span.clone())
	_sq := self.func.emit(
		self.cur,
		MOP_LOCAL_STORE,
		TY_VOID,
		piece_len_loc,
		plen,
		span.clone(),
	)
	self.loop_continues.append(step)
	self.loop_exits.append(exit)
	self.loop_deferred_depths.append(self.deferred_scopes.length())
	self.lower_stmt(hir, body_h)
	void self.loop_deferred_depths.pop()
	void self.loop_continues.pop()
	void self.loop_exits.pop()
	if not self.func.is_terminated(self.cur) {
		self.func.terminate(self.cur, MOP_JMP, step, 0, span.clone())
	}
	self.cur = step

	// `at` moves past the piece and its separator.
	plen_s := self.func.emit(
		self.cur,
		MOP_LOCAL_LOAD,
		TY_INT,
		piece_len_loc,
		0,
		span.clone(),
	)
	at_s := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, at_loc, 0, span.clone())
	zero_s := self.func.add_int(0)
	sl := self.func.emit(
		self.cur,
		if chars { MOP_ICONST } else { MOP_LOCAL_LOAD },
		TY_INT,
		if chars { zero_s } else { step_loc },
		0,
		span.clone(),
	)
	t1 := self.func.emit(self.cur, MOP_ADD_CHK, TY_INT, at_s, plen_s, span.clone())
	var t2 = self.func.emit(self.cur, MOP_ADD_CHK, TY_INT, t1, sl, span.clone())
	if lines {
		t2 = self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, step_loc, 0, span.clone())
	}

	_su := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, at_loc, t2, span.clone())
	self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
	self.cur = exit
}

// A statement; a scope's close of a resource that was handed on is not lowered, and one
// that runs only while its owner still holds the value is guarded by the owner's flag.
fn var LowerFn.lower_stmt(hir HirModule, node UInt32, keep_temps Bool = false) Void {
	if node == HIR_NONE or self.func.is_terminated(
		self.cur
	) { return }
	if self.skip_closes.contains(
		node
	) { return }

	sc_lid := self.shared.scope_close_local.get(node)
	if (
		sc_lid != null
		and sc_lid.to_int() < self.owner_locals.length()
		and not self.owner_locals[sc_lid.to_int()]
		and not (
			sc_lid.to_int() < self.func.local_is_ptr.length()
			and self.func.local_is_ptr[sc_lid.to_int()]
		)
		and not (
			sc_lid.to_int() < self.func.param_is_var.length()
			and self.func.param_is_var[sc_lid.to_int()]
		)
	) {
		return
	}

	if sc_lid != null {
		self.closed_locals.add(sc_lid)
	}

	shield := (
		(sc_lid != null or hir.discard_closes.contains(node))
		and self.shared.unwinding_fns.length() >= 5
		and self.unwind_close_cont == MIR_NONE
	)
	cond_root := self.cond_closes.get(node)
	var flag UInt32? = null
	if cond_root != null { flag = self.drop_flag_for(cond_root) }

	fid := flag or 0

	if flag == null {
		if shield {
			self.lower_shielded_stmt(hir, node, hir.span(node).clone())
		} else {
			self.lower_stmt_node(hir, node, keep_temps)
		}

		return
	}

	span := hir.span(node).clone()
	fv := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_BOOL, fid, 0, span.clone())
	run_blk := self.func.new_block()
	done_blk := self.func.new_block()
	bex := self.func.push_extra(run_blk)
	_e := self.func.push_extra(done_blk)
	self.func.terminate(self.cur, MOP_BRIF, fv, bex, span.clone())
	self.cur = run_blk

	if shield {
		self.lower_shielded_stmt(hir, node, span.clone())
	} else {
		self.lower_stmt_node(hir, node, keep_temps)
	}

	if not self.func.is_terminated(self.cur) {
		self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span)
	}
	self.cur = done_blk
}

fn var LowerFn.lower_shielded_stmt(hir HirModule, node UInt32, move span Span) Void {
	shield_in := self.shared.unwinding_fns[3]
	shield_out := self.shared.unwinding_fns[4]
	none_ex := self.func.push_extra(0)
	shield_out_blk := self.func.new_block()
	_si := self.func.emit(self.cur, MOP_CALL, TY_VOID, shield_in, none_ex, span.clone())
	prev_cont := self.unwind_close_cont
	self.unwind_close_cont = shield_out_blk
	self.lower_stmt_node(hir, node)
	self.unwind_close_cont = prev_cont
	if not self.func.is_terminated(self.cur) {
		self.func.terminate(self.cur, MOP_JMP, shield_out_blk, 0, span.clone())
	}
	self.cur = shield_out_blk

	_so := self.func.emit(self.cur, MOP_CALL, TY_VOID, shield_out, none_ex, span)
}

fn var LowerFn.emit_owned_for_cleanup(
	hir HirModule,
	ofl OwnedForLoop,
	move span Span,
) Void {
	if self.func.is_terminated(self.cur) { return }

	ci := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, ofl.idx_loc, 0, span.clone())
	one_idx := self.func.add_int(1)
	one_v := self.func.emit(self.cur, MOP_ICONST, TY_INT, one_idx, 0, span.clone())
	start_j := self.func.emit(self.cur, MOP_ADD_CHK, TY_INT, ci, one_v, span.clone())
	j_loc := self.func.add_local(TY_INT)
	_sj := self.func.emit(
		self.cur,
		MOP_LOCAL_STORE,
		TY_VOID,
		j_loc,
		start_j,
		span.clone(),
	)
	head_blk := self.func.new_block()
	body_blk := self.func.new_block()
	done_blk := self.func.new_block()
	self.func.terminate(self.cur, MOP_JMP, head_blk, 0, span.clone())
	self.cur = head_blk

	jv := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, j_loc, 0, span.clone())
	len_v := self.func.emit(
		self.cur,
		MOP_LOCAL_LOAD,
		TY_INT,
		ofl.len_loc,
		0,
		span.clone(),
	)
	cond := self.func.emit(self.cur, MOP_CMP_LT, TY_BOOL, jv, len_v, span.clone())
	bex := self.func.push_extra(body_blk)
	_e := self.func.push_extra(done_blk)
	self.func.terminate(self.cur, MOP_BRIF, cond, bex, span.clone())
	self.cur = body_blk

	lv_b := self.func.emit(
		self.cur,
		MOP_LOCAL_LOAD,
		ofl.list_ty,
		ofl.list_loc,
		0,
		span.clone(),
	)
	jv_b := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, j_loc, 0, span.clone())
	ev := self.func.emit(self.cur, MOP_LIST_GET, ofl.elem_ty, lv_b, jv_b, span.clone())
	eloc := self.func.add_local(ofl.elem_ty)
	_se := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, eloc, ev, span.clone())

	if type_has_close(hir, self.shared.close_fns, ofl.elem_ty, 0) {
		self.emit_close_temp(hir, ofl.elem_ty, eloc, span.clone(), 0)
	} else {
		self.emit_unclosed_drop_local(hir, ofl.elem_ty, eloc, span.clone(), 0)
	}

	one_idx2 := self.func.add_int(1)
	one_v2 := self.func.emit(self.cur, MOP_ICONST, TY_INT, one_idx2, 0, span.clone())
	jv_n := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, j_loc, 0, span.clone())
	nxt := self.func.emit(self.cur, MOP_ADD_CHK, TY_INT, jv_n, one_v2, span.clone())
	_sn := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, j_loc, nxt, span.clone())
	self.func.terminate(self.cur, MOP_JMP, head_blk, 0, span.clone())
	self.cur = done_blk

	lp := self.func.emit(
		self.cur,
		MOP_LOCAL_ADDR,
		TY_INT,
		ofl.list_loc,
		0,
		span.clone(),
	)
	_fr := self.func.emit(self.cur, MOP_LIST_FREE_RAW, TY_VOID, lp, 0, span)
}

fn var LowerFn.lower_stmt_node(
	hir HirModule,
	node UInt32,
	keep_temps Bool = false,
) Void {
	mark := self.pend_local.length()
	saved_span := self.stmt_span.clone()

	if node != HIR_NONE and hir.tag(node) != HK_BLOCK {
		sp := hir.span(node)
		if sp.start != 0 or sp.end != 0 {
			self.stmt_span = sp.clone()
		}
	}

	self.lower_stmt_body(hir, node)
	self.stmt_span = saved_span

	if node != HIR_NONE {
		span := hir.span(node).clone()
		if not keep_temps {
			self.drop_temps(hir, mark, span.clone())
		}

		tag := hir.tag(node)

		// A list loop drops its name at the end of each iteration (`lower_stmt_body`);
		// after the loop the name holds the last element again, already dropped.
		if (
			not self.func.is_terminated(self.cur)
			and tag != HK_BLOCK
			and tag != HK_RETURN
			and tag != HK_BREAK
			and tag != HK_CONTINUE
			and tag != HK_FOR_LIST
		) {
			self.emit_drops_for(hir, node, false, span, run_closes: true)
		}
	}
}

fn var LowerFn.lower_stmt_body(hir HirModule, node UInt32) Void {
	if node == HIR_NONE or self.func.is_terminated(
		self.cur
	) { return }

	tag := hir.tag(node)
	span := hir.span(node).clone()

	if tag == HK_BLOCK {
		ex := hir.lhs(node).to_int()
		count := hir.rhs(node).to_int()
		block_drops := if self.drops_enabled {
			(self.exit_drops.get(node) or List[DropSite]()).clone()
		} else {
			List[DropSite]()
		}
		var drop_idx = 0
		var partial_moved_root = PLACE_NONE
		self.deferred_scopes.append(List[DeferredClose]())

		var close_tail_start = count

		while close_tail_start > 0 {
			prev_st := hir.extra[ex + close_tail_start - 1]
			prev_lid := self.shared.scope_close_local.get(prev_st)
			if prev_lid == null { break }

			if close_tail_start < count {
				next_st := hir.extra[ex + close_tail_start]
				next_lid := self.shared.scope_close_local.get(next_st)
				if next_lid != null and prev_lid < next_lid { break }
			}

			close_tail_start -= 1
		}

		for i in 0..count {
			if self.func.is_terminated(self.cur) { break }

			st := hir.extra[ex + i]
			sc_lid := self.shared.scope_close_local.get(st)

			if sc_lid != null and i >= close_tail_start {
				while (
					drop_idx < block_drops.length()
					and self.place_root(
						block_drops[drop_idx].local_id
					) > sc_lid
				) {
					ds := block_drops[drop_idx]
					ds_is_field := (
						ds.local_id.to_int() < self.place_parent.length()
						and self.place_parent[
							ds.local_id.to_int()
						] != PLACE_NONE
					)
					if not ds_is_field {
						self.drain_top_deferred(hir, ds.local_id, span.clone())
					}
					self.emit_drop_site(hir, ds, false, span.clone())
					drop_idx += 1
				}
			}

			if sc_lid != null and sc_lid != partial_moved_root {
				var si = self.deferred_scopes.length() - 1

				while si >= 0 {
					var di = self.deferred_scopes[si].length() - 1

					while di >= 0 {
						dc := self.deferred_scopes[si][di]
						if dc.after_lid >= sc_lid {
							self.emit_deferred_close(hir, dc, span.clone())
						}
						di -= 1
					}

					si -= 1
				}
			}

			if hir.tag(st) == HK_LOCAL_DEF {
				var rhs = hir.rhs(st)
				while (
					rhs != HIR_NONE
					and (
						hir.tag(rhs) == HK_NULLABLE_WRAP
						or hir.tag(rhs) == HK_RES_OK
					)
				) {
					rhs = hir.lhs(rhs)
				}

				// A copied scalar leaves its record whole.
				p := self.place_of_expr(hir, rhs)
				if (
					p != null
					and not is_copy_type(hir.ty(rhs))
					and p.to_int() < self.place_parent.length()
					and self.place_parent[p.to_int()] != PLACE_NONE
				) {
					partial_moved_root = self.place_root(p)
				}
			}

			self.lower_stmt(hir, st)
		}

		if not self.func.is_terminated(self.cur) {
			while drop_idx < block_drops.length() {
				ds := block_drops[drop_idx]
				ds_is_field := (
					ds.local_id.to_int() < self.place_parent.length()
					and self.place_parent[
						ds.local_id.to_int()
					] != PLACE_NONE
				)
				if not ds_is_field {
					self.drain_top_deferred(hir, ds.local_id, span.clone())
				}
				self.emit_drop_site(hir, ds, false, span.clone())
				drop_idx += 1
			}

			self.drain_top_deferred(hir, 0, span.clone())
			self.emit_close_drops(hir, node, span.clone())

			if (
				self.close_err_flag != MIR_NONE
				and self.deferred_scopes.length() > 1
				and not self.func.is_terminated(self.cur)
			) {
				has_c := self.func.emit(
					self.cur,
					MOP_LOCAL_LOAD,
					TY_BOOL,
					self.close_err_flag,
					0,
					span.clone(),
				)
				cerr_bb := self.func.new_block()
				cont_bb := self.func.new_block()
				cex := self.func.push_extra(cerr_bb)
				_cc := self.func.push_extra(cont_bb)
				self.func.terminate(self.cur, MOP_BRIF, has_c, cex, span.clone())
				self.cur = cerr_bb
				self.drain_deferred_down_to(hir, 0, span.clone())

				err_ty := self.func.local_types[self.close_err_loc.to_int()]
				err_v := self.func.emit(
					self.cur,
					MOP_LOCAL_LOAD,
					err_ty,
					self.close_err_loc,
					0,
					span.clone(),
				)
				res_e := self.func.emit(
					self.cur,
					MOP_RES_ERR,
					self.func.ret_type,
					err_v,
					0,
					span.clone(),
				)
				self.func.terminate(self.cur, MOP_RET, res_e, 0, span)
				self.cur = cont_bb
			}
		}

		void self.deferred_scopes.pop()
		return
	}

	if tag == HK_RETURN {
		expr := hir.lhs(node)
		var val = if expr != HIR_NONE {
			self.lower_expr(hir, expr)
		} else {
			MIR_NONE
		}

		if self.func_ret_borrow and expr != HIR_NONE and val != MIR_NONE {
			vty := self.func.tys[val.to_int()]
			if is_iface_mir_ty(hir, vty) and not is_fresh_iface_expr(hir, expr) {
				val = self.func.emit(self.cur, MOP_IFACE_OWN, vty, val, 0, span.clone())
			}
		}

		if self.func_ret_borrow and expr != HIR_NONE and val != MIR_NONE {
			val = self.own_borrowed_error(hir, expr, val, span.clone())
		}
		self.release_temps(hir, 0, 0, span.clone())

		if self.drops_enabled {
			ret_moved_place := if expr != HIR_NONE {
				self.place_of_expr(hir, expr)
			} else {
				null
			}
			ret_moved_root := if ret_moved_place != null {
				self.place_root(ret_moved_place or PLACE_NONE)
			} else {
				PLACE_NONE
			}
			ret_sites := self.exit_drops.get(node)

			if ret_sites != null {
				for site in ret_sites.clone() {
					is_field := (
						site.local_id.to_int() < self.place_parent.length()
						and self.place_parent[
							site.local_id.to_int()
						] != PLACE_NONE
					)
					site_root := self.place_root(site.local_id)
					is_moved_remainder := is_field and site_root == ret_moved_root

					if not is_moved_remainder {
						// Drain any deferred overwrites that happened after this local
						// was declared, across all active scopes in LIFO order.
						var si = self.deferred_scopes.length() - 1

						while si >= 0 {
							var di = self.deferred_scopes[si].length() - 1

							while di >= 0 {
								dc := self.deferred_scopes[si][di]
								if dc.after_lid >= site_root {
									self.emit_deferred_close(hir, dc, span.clone())
								}
								di -= 1
							}

							si -= 1
						}
					}

					self.emit_drop_site(hir, site, false, span.clone())
				}
			}

			self.drain_deferred_down_to(hir, 0, span.clone())

			var ofi = self.owned_for_loops.length() - 1

			while ofi >= 0 {
				ofl := self.owned_for_loops[ofi]
				self.emit_owned_for_cleanup(hir, ofl, span.clone())
				ofi -= 1
			}
		}

		self.emit_ret_with_close_err(val, span)
		return
	}

	if tag == HK_LOCAL_DEF or tag == HK_LOCAL_SET {
		local_id := hir.lhs(node)
		rhs := hir.rhs(node)
		var val = self.lower_expr(hir, rhs)
		lty := self.func.local_types[local_id.to_int()]
		val = self.own_iface_val(hir, rhs, val, lty, span.clone())

		if tag == HK_LOCAL_SET {
			self.emit_drops_for(hir, node, true, span.clone(), run_closes: true)
		} else if (
			local_id.to_int() < self.user_locals.length()
			and self.user_locals[local_id.to_int()]
			and local_id > self.max_declared_lid
		) {
			self.max_declared_lid = local_id
		}

		_s := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			local_id,
			val,
			span.clone(),
		)
		self.set_place_flags(local_id, true, span)
		return
	}

	if tag == HK_FIELD_SET {
		lid := hir.lhs(node)
		ex := hir.rhs(node).to_int()
		fidx := hir.extra[ex]
		val := self.lower_expr(hir, hir.extra[ex + 1])
		self.emit_drops_for(hir, node, true, span.clone(), run_closes: true)

		u_ty := self.func.local_types[lid.to_int()]

		if is_struct_ty(u_ty) and hir.structs[struct_idx(u_ty)].is_c_union {
			slot := self.c_zeroed_slot(hir, u_ty, span.clone())
			_st := self.func.emit(
				self.cur,
				MOP_C_STORE,
				TY_VOID,
				slot,
				val,
				span.clone(),
			)
			updated := self.func.emit(self.cur, MOP_C_LOAD, u_ty, slot, 0, span.clone())
			_ls := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				lid,
				updated,
				span,
			)
			return
		}

		mex := self.func.push_extra(fidx)
		_v := self.func.push_extra(val)
		_s := self.func.emit(self.cur, MOP_FIELD_SET, TY_VOID, lid, mex, span.clone())
		child := self.place_child_map.get(place_child_key(lid, fidx))
		if child != null { self.set_place_flags(child, true, span) }
		return
	}

	if tag == HK_BREAK {
		min_d := if self.loop_deferred_depths.is_empty() {
			0
		} else {
			self.loop_deferred_depths[self.loop_deferred_depths.length() - 1]
		}
		self.drain_deferred_down_to(hir, min_d, span.clone())
		self.emit_drops_for(hir, node, false, span.clone(), run_closes: true)

		if not self.loop_exits.is_empty() {
			target := self.loop_exits[self.loop_exits.length() - 1]
			self.func.terminate(self.cur, MOP_JMP, target, 0, span)
		}

		return
	}

	if tag == HK_CONTINUE {
		min_d := if self.loop_deferred_depths.is_empty() {
			0
		} else {
			self.loop_deferred_depths[self.loop_deferred_depths.length() - 1]
		}
		self.drain_deferred_down_to(hir, min_d, span.clone())
		self.emit_drops_for(hir, node, false, span.clone(), run_closes: true)

		if not self.loop_continues.is_empty() {
			target := self.loop_continues[self.loop_continues.length() - 1]
			self.func.terminate(self.cur, MOP_JMP, target, 0, span)
		}

		return
	}

	if tag == HK_WHILE {
		head := self.func.new_block()
		body := self.func.new_block()
		exit := self.func.new_block()
		self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
		self.cur = head

		cond_mark := self.pend_local.length()
		cond := self.lower_expr(hir, hir.lhs(node))
		self.drop_temps(hir, cond_mark, span.clone())

		ex := self.func.push_extra(body)
		_e := self.func.push_extra(exit)
		self.func.terminate(self.cur, MOP_BRIF, cond, ex, span.clone())
		self.cur = body
		self.loop_continues.append(head)
		self.loop_exits.append(exit)
		self.loop_deferred_depths.append(self.deferred_scopes.length())
		self.lower_stmt(hir, hir.rhs(node))
		void self.loop_deferred_depths.pop()
		void self.loop_continues.pop()
		void self.loop_exits.pop()
		if not self.func.is_terminated(self.cur) {
			self.func.terminate(self.cur, MOP_JMP, head, 0, span)
		}
		self.cur = exit
		return
	}

	if tag == HK_FOR_RANGE {
		vid := hir.lhs(node)
		ex := hir.rhs(node).to_int()
		start_val := self.lower_expr(hir, hir.extra[ex])
		end_val := self.lower_expr(hir, hir.extra[ex + 1])
		end_loc := self.func.add_local(TY_INT)
		_s0 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			vid,
			start_val,
			span.clone(),
		)
		_s1 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			end_loc,
			end_val,
			span.clone(),
		)
		head := self.func.new_block()
		body := self.func.new_block()
		step := self.func.new_block()
		exit := self.func.new_block()
		self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
		self.cur = head

		cur_i := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, vid, 0, span.clone())
		cur_e := self.func.emit(
			self.cur,
			MOP_LOCAL_LOAD,
			TY_INT,
			end_loc,
			0,
			span.clone(),
		)
		cond := self.func.emit(
			self.cur,
			MOP_CMP_LT,
			TY_BOOL,
			cur_i,
			cur_e,
			span.clone(),
		)
		bex := self.func.push_extra(body)
		_b2 := self.func.push_extra(exit)
		self.func.terminate(self.cur, MOP_BRIF, cond, bex, span.clone())
		self.cur = body
		self.loop_continues.append(step)
		self.loop_exits.append(exit)
		self.loop_deferred_depths.append(self.deferred_scopes.length())
		self.lower_stmt(hir, hir.extra[ex + 2])
		void self.loop_deferred_depths.pop()
		void self.loop_continues.pop()
		void self.loop_exits.pop()
		if not self.func.is_terminated(self.cur) {
			self.func.terminate(self.cur, MOP_JMP, step, 0, span.clone())
		}
		self.cur = step

		si := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, vid, 0, span.clone())
		one_idx := self.func.add_int(1)
		one := self.func.emit(self.cur, MOP_ICONST, TY_INT, one_idx, 0, span.clone())
		nxt := self.func.emit(self.cur, MOP_ADD_CHK, TY_INT, si, one, span.clone())
		_sn := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			vid,
			nxt,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, head, 0, span)
		self.cur = exit
		return
	}

	if tag == HK_LIST_SET {
		self.emit_list_set_node(hir, node, span)
		return
	}

	if tag == HK_MAP_SET {
		ptr_v := self.lower_expr(hir, hir.lhs(node))
		ex := hir.rhs(node).to_int()
		kv := self.keep_copy(node, self.lower_expr(hir, hir.extra[ex]), span.clone())
		vv := self.lower_expr(hir, hir.extra[ex + 1])
		mex := self.func.push_extra(kv)
		_v := self.func.push_extra(vv)
		_s := self.func.emit(self.cur, MOP_MAP_SET, TY_VOID, ptr_v, mex, span)
		return
	}

	if tag == HK_PTR_STORE or tag == HK_WRITEBACK {
		vv := self.lower_expr(hir, hir.rhs(node))
		self.emit_drops_for(hir, node, true, span.clone(), run_closes: true)

		ptr_v := self.lower_expr(hir, hir.lhs(node))
		_s := self.func.emit(self.cur, MOP_PTR_STORE, TY_VOID, ptr_v, vv, span)
		return
	}

	if tag == HK_FOR_LIST {
		vid := hir.lhs(node)
		ex := hir.rhs(node).to_int()
		list_h := hir.extra[ex]
		body_h := hir.extra[ex + 1]

		if hir.tag(list_h) == HK_STR_LINES {
			self.lower_for_split(
				hir,
				vid,
				hir.lhs(list_h),
				HIR_NONE,
				body_h,
				FOR_LINES,
				span.clone(),
			)
			return
		}

		chars_h := self.chars_receiver(hir, list_h)

		if chars_h != HIR_NONE {
			self.lower_for_split(
				hir,
				vid,
				chars_h,
				HIR_NONE,
				body_h,
				FOR_CHARS,
				span.clone(),
			)
			return
		}

		if hir.tag(list_h) == HK_STR_SPLIT {
			self.lower_for_split(
				hir,
				vid,
				hir.lhs(list_h),
				hir.rhs(list_h),
				body_h,
				FOR_SPLIT,
				span.clone(),
			)
			return
		}

		list_v := self.lower_expr(hir, list_h)
		ety := self.func.local_types[vid.to_int()]
		is_owned_loop := (
			self.drops_enabled
			and vid.to_int() < self.owner_locals.length()
			and self.owner_locals[vid.to_int()]
		)
		if is_owned_loop {
			self.clear_move_flag(hir, node, span.clone())
		}

		list_loc := self.func.add_local(hir.ty(list_h))
		_sl := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			list_loc,
			list_v,
			span.clone(),
		)
		len_v := self.func.emit(self.cur, MOP_LIST_LEN, TY_INT, list_v, 0, span.clone())
		len_loc := self.func.add_local(TY_INT)
		_sn := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			len_loc,
			len_v,
			span.clone(),
		)
		idx_loc := self.func.add_local(TY_INT)
		z_idx := self.func.add_int(0)
		z_val := self.func.emit(self.cur, MOP_ICONST, TY_INT, z_idx, 0, span.clone())
		_si := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			idx_loc,
			z_val,
			span.clone(),
		)
		head := self.func.new_block()
		body := self.func.new_block()
		step := self.func.new_block()
		exit := self.func.new_block()
		self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
		self.cur = head

		ci := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, span.clone())
		cl := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, len_loc, 0, span.clone())
		cond := self.func.emit(self.cur, MOP_CMP_LT, TY_BOOL, ci, cl, span.clone())
		bex := self.func.push_extra(body)
		_b2 := self.func.push_extra(exit)
		self.func.terminate(self.cur, MOP_BRIF, cond, bex, span.clone())
		self.cur = body

		lv := self.func.emit(
			self.cur,
			MOP_LOCAL_LOAD,
			hir.ty(list_h),
			list_loc,
			0,
			span.clone(),
		)
		iv := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, span.clone())
		elem := self.func.emit(self.cur, MOP_LIST_GET, ety, lv, iv, span.clone())
		_sv := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			vid,
			elem,
			span.clone(),
		)
		self.set_place_flags(vid, true, span.clone())
		self.loop_continues.append(step)
		self.loop_exits.append(exit)
		self.loop_deferred_depths.append(self.deferred_scopes.length())
		if is_owned_loop {
			self.owned_for_loops.append(
				OwnedForLoop(
					list_loc,
					idx_loc,
					len_loc,
					hir.ty(list_h),
					ety,
				)
			)
		}
		self.lower_stmt(hir, body_h)
		if is_owned_loop { void self.owned_for_loops.pop() }
		void self.loop_deferred_depths.pop()
		void self.loop_continues.pop()
		void self.loop_exits.pop()

		if not self.func.is_terminated(self.cur) {
			self.emit_drops_for(hir, node, false, span.clone(), run_closes: true)
			self.func.terminate(self.cur, MOP_JMP, step, 0, span.clone())
		}

		self.cur = step

		si := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, span.clone())
		o_idx := self.func.add_int(1)
		one := self.func.emit(self.cur, MOP_ICONST, TY_INT, o_idx, 0, span.clone())
		nxt := self.func.emit(self.cur, MOP_ADD_CHK, TY_INT, si, one, span.clone())
		_su := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			idx_loc,
			nxt,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
		self.cur = exit
		if is_owned_loop {
			self.emit_owned_for_cleanup(
				hir,
				OwnedForLoop(
					list_loc,
					idx_loc,
					len_loc,
					hir.ty(list_h),
					ety,
				),
				span,
			)
		}
		return
	}

	if tag == HK_EXPR_STMT {
		expr := hir.lhs(node)
		before := self.pend_local.length()
		v := self.lower_expr(hir, expr)
		if (
			hir.close_temps.contains(expr)
			and v != MIR_NONE
			and not self.func.is_terminated(self.cur)
			and self.record_close_result(hir, hir.ty(expr), v, span.clone())
		) {
			if self.pend_local.length() > before {
				self.forget_temps(self.pend_local.length() - 1)
			}
		}
		return
	}

	_v := self.lower_expr(hir, node)
}

fn is_plain_bin_tag(tag UInt8) Bool {
	return (
		tag == HK_ADD_CHECKED
		or tag == HK_SUB_CHECKED
		or tag == HK_MUL_CHECKED
		or tag == HK_DIV_CHECKED
		or tag == HK_MOD_CHECKED
		or tag == HK_CMP_EQ
		or tag == HK_CMP_NE
		or tag == HK_CMP_LT
		or tag == HK_CMP_LE
		or tag == HK_CMP_GT
		or tag == HK_CMP_GE
	)
}

fn map_bin_op(tag UInt8) UInt8 {
	if tag == HK_ADD_CHECKED { return MOP_ADD_CHK }
	if tag == HK_SUB_CHECKED { return MOP_SUB_CHK }
	if tag == HK_MUL_CHECKED { return MOP_MUL_CHK }
	if tag == HK_DIV_CHECKED { return MOP_DIV_CHK }
	if tag == HK_MOD_CHECKED { return MOP_MOD_CHK }
	if tag == HK_CMP_EQ { return MOP_CMP_EQ }
	if tag == HK_CMP_NE { return MOP_CMP_NE }
	if tag == HK_CMP_LT { return MOP_CMP_LT }
	if tag == HK_CMP_LE { return MOP_CMP_LE }
	if tag == HK_CMP_GT { return MOP_CMP_GT }
	if tag == HK_CMP_GE { return MOP_CMP_GE }
	if tag == HK_AND { return MOP_AND }

	return MOP_OR
}

// A call of an extern that returns `T!`: the runtime answers
// `Result[T, NativeFailure]`, and a failure becomes the `Error` through the one builder
// in core, which words the status from the native's domain and the file's
// `// ms: words` lines.
fn var LowerFn.lower_status_call(
	hir HirModule,
	callee,
	mex,
	raw_ty,
	ty UInt32,
	move span Span,
) UInt32 {
	raw := self.func.emit(self.cur, MOP_CALL, raw_ty, callee, mex, span.clone())
	is_ok := self.func.emit(self.cur, MOP_RES_IS_OK, TY_BOOL, raw, 0, span.clone())
	ok_blk := self.func.new_block()
	err_blk := self.func.new_block()
	join_blk := self.func.new_block()
	tmp := self.func.add_local(ty)
	bex := self.func.push_extra(ok_blk)
	_e := self.func.push_extra(err_blk)
	self.func.terminate(self.cur, MOP_BRIF, is_ok, bex, span.clone())
	self.cur = ok_blk

	ok_ty := hir.result_oks[(ty - MIR_TY_RESULT_BASE).to_int()]
	var payload UInt32 = 0
	if ok_ty != TY_VOID {
		payload = self.func.emit(
			self.cur,
			MOP_RES_UNWRAP_OK,
			ok_ty,
			raw,
			0,
			span.clone(),
		)
	}

	good := self.func.emit(self.cur, MOP_RES_OK, ty, payload, 0, span.clone())
	_s0 := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, tmp, good, span.clone())
	self.func.terminate(self.cur, MOP_JMP, join_blk, 0, span.clone())
	self.cur = err_blk

	failure := self.func.emit(
		self.cur,
		MOP_RES_UNWRAP_ERR,
		hir.native_failure_ty,
		raw,
		0,
		span.clone(),
	)
	status := self.func.emit(
		self.cur,
		MOP_FIELD_GET,
		TY_UINT8,
		failure,
		0,
		span.clone(),
	)
	said := self.func.emit(self.cur, MOP_FIELD_GET, TY_STRING, failure, 1, span.clone())
	domain_text := hir.funcs[callee.to_int()].status_domain.clone()
	domain_idx := self.func.add_string(domain_text)
	domain := self.func.emit(
		self.cur,
		MOP_SCONST,
		TY_STRING,
		domain_idx,
		0,
		span.clone(),
	)
	words_idx := self.func.add_string(hir.funcs[callee.to_int()].status_words.clone())
	words := self.func.emit(self.cur, MOP_SCONST, TY_STRING, words_idx, 0, span.clone())
	build := self.func.push_extra(4)
	_a0 := self.func.push_extra(status)
	_a1 := self.func.push_extra(domain)
	_a2 := self.func.push_extra(said)
	_a3 := self.func.push_extra(words)
	error := self.func.emit(
		self.cur,
		MOP_CALL,
		hir.error_struct_ty,
		hir.status_error_fn.to_uint32() or 0,
		build,
		span.clone(),
	)
	bad := self.func.emit(self.cur, MOP_RES_ERR, ty, error, 0, span.clone())
	_s1 := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, tmp, bad, span.clone())
	self.func.terminate(self.cur, MOP_JMP, join_blk, 0, span.clone())
	self.cur = join_blk
	return self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, tmp, 0, span)
}

// The value `v` the consumer at `node` is handed, copied when the flow graph says its
// owner keeps the original. A string, list or map is copied by its own operation.
fn var LowerFn.keep_copy(node, v UInt32, span Span) UInt32 {
	if not self.drops_enabled or not self.copy_nodes.contains(
		node
	) { return v }

	ty := self.func.tys[v.to_int()]
	if ty == MIR_TY_STRING {
		return self.func.emit(self.cur, MOP_STR_CLONE, ty, v, 0, span.clone())
	}
	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		return self.func.emit(self.cur, MOP_LIST_CLONE, ty, v, 0, span.clone())
	}
	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_SET_BASE {
		return self.func.emit(self.cur, MOP_MAP_CLONE, ty, v, 0, span.clone())
	}
	if ty >= MIR_TY_STRUCT_BASE or mir_is_bytes(ty) {
		return self.func.emit(self.cur, MOP_VALUE_COPY, ty, v, 0, span.clone())
	}

	return v
}

// A call that never returns has no value, yet it can stand where one is expected
// (`items.set(index: panic(..), ..)`). The code after it is dead, so give the consumer
// a value of the type it expects: a read of a local that is never written.
fn var LowerFn.lower_expr_as(hir HirModule, node, want UInt32) UInt32 {
	v := self.lower_expr(hir, node)
	if (
		v == MIR_NONE
		or want == TY_VOID
		or self.func.is_terminated(self.cur)
		or self.func.tys[v.to_int()] != TY_VOID
	) { return v }

	loc := self.func.add_local(want)
	return self.func.emit(
		self.cur,
		MOP_LOCAL_LOAD,
		want,
		loc,
		0,
		hir.span(node).clone(),
	)
}

fn var LowerFn.lower_expr(hir HirModule, node UInt32) UInt32 {
	v := self.lower_expr_node(hir, node)
	is_err_only := self.err_only_temps.contains(node)
	if (
		not self.drops_enabled
		or v == MIR_NONE
		or self.func.is_terminated(self.cur)
		or (
			not self.temp_nodes.contains(node)
			and not hir.close_temps.contains(node)
			and not is_err_only
		)
	) { return v }

	// A fresh value used in place is kept in a local so the statement's end can drop
	// it.
	ty := hir.ty(node)
	loc := self.func.add_local(ty)
	span := hir.span(node).clone()
	_s := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, loc, v, span)
	self.pend_local.append(loc)
	self.pend_ty.append(ty)
	self.pend_flag.append(MIR_NONE)
	if is_err_only {
		self.err_only_temp_locs.add(loc)
	}
	return v
}

// Forgets the temporaries made since `mark`.
fn var LowerFn.forget_temps(mark Int) Void {
	while self.pend_local.length() > mark {
		void self.pend_local.pop()
		void self.pend_ty.pop()
		void self.pend_flag.pop()
	}
}

fn var LowerFn.ensure_close_err_slot(err_ty UInt32) Void {
	if self.close_err_flag == MIR_NONE {
		self.close_err_loc = self.func.add_local(err_ty)
		self.close_err_flag = self.func.add_local(TY_BOOL)
		self.deferred_init_flags.append(self.close_err_flag)
	}
}

fn var LowerFn.ensure_incompat_close_err_slot() Void {
	if self.incompat_close_err_flag == MIR_NONE {
		self.incompat_close_err_flag = self.func.add_local(TY_BOOL)
		self.deferred_init_flags.append(self.incompat_close_err_flag)
	}
}

fn var LowerFn.record_close_result(
	hir HirModule,
	cret_ty,
	cres UInt32,
	move span Span,
) Bool {
	if (not mir_is_result(cret_ty) or not mir_is_result(self.func.ret_type)) {
		return false
	}

	c_eri := (cret_ty - MIR_TY_RESULT_BASE).to_int()
	f_eri := (self.func.ret_type - MIR_TY_RESULT_BASE).to_int()
	if c_eri >= hir.result_errs.length() or f_eri >= hir.result_errs.length() {
		return false
	}

	if hir.result_errs[c_eri] != hir.result_errs[f_eri] {
		self.ensure_incompat_close_err_slot()

		rloc := self.func.add_local(cret_ty)
		_sr := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			rloc,
			cres,
			span.clone(),
		)
		rval := self.func.emit(self.cur, MOP_LOCAL_LOAD, cret_ty, rloc, 0, span.clone())
		is_ok := self.func.emit(self.cur, MOP_RES_IS_OK, TY_BOOL, rval, 0, span.clone())
		done_bb := self.func.new_block()
		err_bb := self.func.new_block()
		bex := self.func.push_extra(done_bb)
		_be := self.func.push_extra(err_bb)
		self.func.terminate(self.cur, MOP_BRIF, is_ok, bex, span.clone())
		self.cur = err_bb

		t_v := self.func.emit(self.cur, MOP_BCONST, TY_BOOL, 1, 0, span.clone())
		_sf := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			self.incompat_close_err_flag,
			t_v,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, done_bb, 0, span.clone())
		self.cur = done_bb

		_dr := self.func.emit(self.cur, MOP_DROP, cret_ty, rloc, MIR_NONE, span)
		return true
	}

	err_ty := hir.result_errs[f_eri]
	self.ensure_close_err_slot(err_ty)

	rloc := self.func.add_local(cret_ty)
	_sr := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, rloc, cres, span.clone())
	rval := self.func.emit(self.cur, MOP_LOCAL_LOAD, cret_ty, rloc, 0, span.clone())
	is_ok := self.func.emit(self.cur, MOP_RES_IS_OK, TY_BOOL, rval, 0, span.clone())
	ok_bb := self.func.new_block()
	err_bb := self.func.new_block()
	save_bb := self.func.new_block()
	drop_bb := self.func.new_block()
	done_bb := self.func.new_block()
	bex := self.func.push_extra(ok_bb)
	_be := self.func.push_extra(err_bb)
	self.func.terminate(self.cur, MOP_BRIF, is_ok, bex, span.clone())
	self.cur = ok_bb

	_dok := self.func.emit(self.cur, MOP_DROP, cret_ty, rloc, MIR_NONE, span.clone())
	self.func.terminate(self.cur, MOP_JMP, done_bb, 0, span.clone())
	self.cur = err_bb

	has_c := self.func.emit(
		self.cur,
		MOP_LOCAL_LOAD,
		TY_BOOL,
		self.close_err_flag,
		0,
		span.clone(),
	)
	cex := self.func.push_extra(drop_bb)
	_cs := self.func.push_extra(save_bb)
	self.func.terminate(self.cur, MOP_BRIF, has_c, cex, span.clone())
	self.cur = save_bb

	ev := self.func.emit(self.cur, MOP_RES_UNWRAP_ERR, err_ty, rval, 0, span.clone())
	_se := self.func.emit(
		self.cur,
		MOP_LOCAL_STORE,
		TY_VOID,
		self.close_err_loc,
		ev,
		span.clone(),
	)
	t_v := self.func.emit(self.cur, MOP_BCONST, TY_BOOL, 1, 0, span.clone())
	_sf := self.func.emit(
		self.cur,
		MOP_LOCAL_STORE,
		TY_VOID,
		self.close_err_flag,
		t_v,
		span.clone(),
	)
	self.func.terminate(self.cur, MOP_JMP, done_bb, 0, span.clone())
	self.cur = drop_bb

	_dd := self.func.emit(self.cur, MOP_DROP, cret_ty, rloc, MIR_NONE, span.clone())
	self.func.terminate(self.cur, MOP_JMP, done_bb, 0, span.clone())
	self.cur = done_bb
	return true
}

// A `&` result's error belongs to the caller, who drops it with the result. When the
// result hands on the error of a parameter the function only borrows (`error(cause)`,
// or the whole `source` result), the error is copied for the caller; the success stays
// the borrow it is.
fn var LowerFn.own_borrowed_error(
	hir HirModule,
	expr,
	val UInt32,
	move span Span,
) UInt32 {
	rty := hir.ty(expr)
	if not mir_is_result(rty) { return val }

	ri := (rty - MIR_TY_RESULT_BASE).to_int()
	if ri >= hir.result_errs.length() { return val }

	err_ty := hir.result_errs[ri]
	if (
		err_ty < MIR_TY_STRUCT_BASE
		and err_ty != MIR_TY_STRING
		and not mir_is_bytes(err_ty)
	) {
		return val
	}

	source := if hir.tag(
		expr
	) == HK_RES_ERR { hir.lhs(expr) } else { expr }
	place := self.place_of_expr(hir, source)
	if place == null { return val }

	root := self.place_root(place)
	if not self.borrowed_params.contains(
		root
	) { return val }

	loc := self.func.add_local(rty)
	is_ok := self.func.emit(self.cur, MOP_RES_IS_OK, TY_BOOL, val, 0, span.clone())
	ok_bb := self.func.new_block()
	err_bb := self.func.new_block()
	done_bb := self.func.new_block()
	bex := self.func.push_extra(ok_bb)
	_be := self.func.push_extra(err_bb)
	self.func.terminate(self.cur, MOP_BRIF, is_ok, bex, span.clone())
	self.cur = ok_bb

	_so := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, loc, val, span.clone())
	self.func.terminate(self.cur, MOP_JMP, done_bb, 0, span.clone())
	self.cur = err_bb

	ev := self.func.emit(self.cur, MOP_RES_UNWRAP_ERR, err_ty, val, 0, span.clone())
	own := self.func.emit(self.cur, MOP_VALUE_COPY, err_ty, ev, 0, span.clone())
	re := self.func.emit(self.cur, MOP_RES_ERR, rty, own, 0, span.clone())
	_se := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, loc, re, span.clone())
	self.func.terminate(self.cur, MOP_JMP, done_bb, 0, span.clone())
	self.cur = done_bb
	return self.func.emit(self.cur, MOP_LOCAL_LOAD, rty, loc, 0, span)
}

fn var LowerFn.emit_ret_with_close_err(val UInt32, move span Span) Void {
	if (
		(
			self.close_err_flag == MIR_NONE
			and self.incompat_close_err_flag == MIR_NONE
		)
		or val == MIR_NONE
		or not mir_is_result(self.func.ret_type)
		or not mir_is_result(self.func.tys[val.to_int()])
	) {
		// A value that is not a result is a call that never returns
		// (`return panic(..)`): there is no outcome to combine a close error with.
		self.func.terminate(self.cur, MOP_RET, val, 0, span)
		return
	}

	if self.incompat_close_err_flag != MIR_NONE and self.panic_fn != MIR_NONE {
		has_inc := self.func.emit(
			self.cur,
			MOP_LOCAL_LOAD,
			TY_BOOL,
			self.incompat_close_err_flag,
			0,
			span.clone(),
		)
		inc_bb := self.func.new_block()
		after_inc_bb := self.func.new_block()
		iex := self.func.push_extra(inc_bb)
		_ia := self.func.push_extra(after_inc_bb)
		self.func.terminate(self.cur, MOP_BRIF, has_inc, iex, span.clone())
		self.cur = inc_bb

		vok := self.func.emit(self.cur, MOP_RES_IS_OK, TY_BOOL, val, 0, span.clone())
		fault_bb := self.func.new_block()
		fex := self.func.push_extra(fault_bb)
		_fa := self.func.push_extra(after_inc_bb)
		self.func.terminate(self.cur, MOP_BRIF, vok, fex, span.clone())
		self.cur = fault_bb

		vloc := self.func.add_local(self.func.ret_type)
		_sv := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			vloc,
			val,
			span.clone(),
		)
		_dv := self.func.emit(
			self.cur,
			MOP_DROP,
			self.func.ret_type,
			vloc,
			MIR_NONE,
			span.clone(),
		)
		msg_idx := (
			self
			.func
			.add_string(
				"a resource could not be closed: its close returned an error"
			)
		)
		msg := self.func.emit(self.cur, MOP_SCONST, TY_STRING, msg_idx, 0, span.clone())
		pex := self.func.push_extra(1)
		_pa := self.func.push_extra(msg)
		_pc := self.func.emit(
			self.cur,
			MOP_CALL,
			TY_VOID,
			self.panic_fn,
			pex,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, after_inc_bb, 0, span.clone())
		self.cur = after_inc_bb
	}

	if self.close_err_flag == MIR_NONE {
		self.func.terminate(self.cur, MOP_RET, val, 0, span)
		return
	}

	has_c := self.func.emit(
		self.cur,
		MOP_LOCAL_LOAD,
		TY_BOOL,
		self.close_err_flag,
		0,
		span.clone(),
	)
	has_err_bb := self.func.new_block()
	no_err_bb := self.func.new_block()
	bex := self.func.push_extra(has_err_bb)
	_bn := self.func.push_extra(no_err_bb)
	self.func.terminate(self.cur, MOP_BRIF, has_c, bex, span.clone())
	self.cur = no_err_bb
	self.func.terminate(self.cur, MOP_RET, val, 0, span.clone())
	self.cur = has_err_bb

	val_ok := self.func.emit(self.cur, MOP_RES_IS_OK, TY_BOOL, val, 0, span.clone())
	ret_cerr_bb := self.func.new_block()
	keep_err_bb := self.func.new_block()
	vex := self.func.push_extra(ret_cerr_bb)
	_vk := self.func.push_extra(keep_err_bb)
	self.func.terminate(self.cur, MOP_BRIF, val_ok, vex, span.clone())
	self.cur = ret_cerr_bb

	vloc := self.func.add_local(self.func.ret_type)
	_sv := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, vloc, val, span.clone())
	_dv := self.func.emit(
		self.cur,
		MOP_DROP,
		self.func.ret_type,
		vloc,
		MIR_NONE,
		span.clone(),
	)
	err_ty := self.func.local_types[self.close_err_loc.to_int()]
	err_v := self.func.emit(
		self.cur,
		MOP_LOCAL_LOAD,
		err_ty,
		self.close_err_loc,
		0,
		span.clone(),
	)
	res_e := self.func.emit(
		self.cur,
		MOP_RES_ERR,
		self.func.ret_type,
		err_v,
		0,
		span.clone(),
	)
	self.func.terminate(self.cur, MOP_RET, res_e, 0, span.clone())
	self.cur = keep_err_bb

	_dc := self.func.emit(
		self.cur,
		MOP_DROP,
		err_ty,
		self.close_err_loc,
		MIR_NONE,
		span.clone(),
	)
	self.func.terminate(self.cur, MOP_RET, val, 0, span)
}

fn var LowerFn.emit_close_direct_temp(
	hir HirModule,
	cfid,
	ty,
	loc UInt32,
	move span Span,
) Void {
	cf := hir.funcs[cfid.to_int()]
	c_is_var := not cf.param_is_var.is_empty() and cf.param_is_var[0]
	arg := if c_is_var {
		self.func.emit(self.cur, MOP_LOCAL_ADDR, ty, loc, 0, span.clone())
	} else {
		self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
	}
	cex := self.func.push_extra(1)
	_a := self.func.push_extra(arg)
	cret_ty := self.shared.close_ret_tys.get(ty) or TY_VOID
	shield := self.shared.unwinding_fns.length() >= 5
	none_ex := if shield { self.func.push_extra(0) } else { 0 }
	if shield {
		_si := self.func.emit(
			self.cur,
			MOP_CALL,
			TY_VOID,
			self.shared.unwinding_fns[3],
			none_ex,
			span.clone(),
		)
	}

	cres := self.func.emit(self.cur, MOP_CALL, cret_ty, cfid, cex, span.clone())
	if shield {
		_so := self.func.emit(
			self.cur,
			MOP_CALL,
			TY_VOID,
			self.shared.unwinding_fns[4],
			none_ex,
			span.clone(),
		)
	}

	// A close that fails in a function that returns a result is the function's close
	// error, which a pending error outranks (`record_close_result`), as it is for the
	// scope-end closes the checker lowers; only a function that cannot return it
	// faults.
	recorded := (
		cret_ty != TY_VOID
		and self.records_close_errors
		and self.unwind_close_cont == MIR_NONE
		and self.record_close_result(hir, cret_ty, cres, span.clone())
	)

	if cret_ty != TY_VOID and not recorded {
		rloc := self.func.add_local(cret_ty)
		_sr := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			rloc,
			cres,
			span.clone(),
		)

		if (
			mir_is_result(cret_ty)
			and self.panic_fn != MIR_NONE
			and self.unwind_close_cont == MIR_NONE
		) {
			rval := self.func.emit(
				self.cur,
				MOP_LOCAL_LOAD,
				cret_ty,
				rloc,
				0,
				span.clone(),
			)
			is_ok := self.func.emit(
				self.cur,
				MOP_RES_IS_OK,
				TY_BOOL,
				rval,
				0,
				span.clone(),
			)
			ok_bb := self.func.new_block()
			err_bb := self.func.new_block()
			bex := self.func.push_extra(ok_bb)
			_be := self.func.push_extra(err_bb)
			self.func.terminate(self.cur, MOP_BRIF, is_ok, bex, span.clone())
			self.cur = err_bb

			msg_idx := (
				self
				.func
				.add_string(
					"a resource could not be closed: its close returned an error"
				)
			)
			msg := self.func.emit(
				self.cur,
				MOP_SCONST,
				TY_STRING,
				msg_idx,
				0,
				span.clone(),
			)
			pex := self.func.push_extra(1)
			_pa := self.func.push_extra(msg)
			_pc := self.func.emit(
				self.cur,
				MOP_CALL,
				TY_VOID,
				self.panic_fn,
				pex,
				span.clone(),
			)
			self.func.terminate(self.cur, MOP_JMP, ok_bb, 0, span.clone())
			self.cur = ok_bb
		}

		_dr := self.func.emit(self.cur, MOP_DROP, cret_ty, rloc, MIR_NONE, span.clone())
	}

	if c_is_var {
		_d := self.func.emit(self.cur, MOP_DROP, ty, loc, MIR_NONE, span)
	}
}

fn var LowerFn.emit_close_struct_temp(
	hir HirModule,
	ty,
	loc UInt32,
	move span Span,
	depth Int,
) Void {
	si := (ty - MIR_TY_STRUCT_BASE).to_int()
	if si >= hir.structs.length() { return }

	s := hir.structs[si]

	if s.is_iface {
		_d := self.func.emit(self.cur, MOP_DROP, ty, loc, MIR_NONE, span)
		return
	}

	var fi = s.field_types.length() - 1

	while fi >= 0 {
		if (
			(fi < s.field_is_ptr.length() and s.field_is_ptr[fi])
			or (fi < s.field_borrows.length() and s.field_borrows[fi])
		) {
			fi -= 1
			continue
		}

		ft := s.field_types[fi]
		sv := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
		fv := self.func.emit(
			self.cur,
			MOP_FIELD_GET,
			ft,
			sv,
			fi.to_uint32() or 0,
			span.clone(),
		)
		floc := self.func.add_local(ft)
		_fs := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			floc,
			fv,
			span.clone(),
		)

		if type_has_close(hir, self.shared.close_fns, ft, depth + 1) {
			self.emit_close_temp(hir, ft, floc, span.clone(), depth + 1)
		} else {
			_fd := self.func.emit(self.cur, MOP_DROP, ft, floc, MIR_NONE, span.clone())
		}

		fi -= 1
	}
}

// Closes/drops every owned field of a fresh struct temporary except `skip_field`, which
// was moved out to the caller.
fn var LowerFn.drop_struct_temp_except(
	hir HirModule,
	ty,
	val UInt32,
	skip_field Int,
	move span Span,
) Void {
	if ty < MIR_TY_STRUCT_BASE { return }

	si := (ty - MIR_TY_STRUCT_BASE).to_int()
	if si >= hir.structs.length() { return }

	s := hir.structs[si]
	if s.is_iface { return }

	loc := self.func.add_local(ty)
	_s := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, loc, val, span.clone())
	var fi = s.field_types.length() - 1

	while fi >= 0 {
		if (
			fi == skip_field
			or (fi < s.field_is_ptr.length() and s.field_is_ptr[fi])
			or (fi < s.field_borrows.length() and s.field_borrows[fi])
		) {
			fi -= 1
			continue
		}

		ft := s.field_types[fi]
		sv := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
		fv := self.func.emit(
			self.cur,
			MOP_FIELD_GET,
			ft,
			sv,
			fi.to_uint32() or 0,
			span.clone(),
		)
		floc := self.func.add_local(ft)
		_fs := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			floc,
			fv,
			span.clone(),
		)

		if type_has_close(hir, self.shared.close_fns, ft, 0) {
			self.emit_close_temp(hir, ft, floc, span.clone(), 0)
		} else if self.drops_enabled {
			_fd := self.func.emit(self.cur, MOP_DROP, ft, floc, MIR_NONE, span.clone())
		}

		fi -= 1
	}
}

fn var LowerFn.emit_close_list_temp(
	hir HirModule,
	ty,
	loc UInt32,
	move span Span,
	depth Int,
) Void {
	li := (ty - MIR_TY_LIST_BASE).to_int()
	if li >= hir.list_elems.length() { return }

	et := hir.list_elems[li]
	lv := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
	ln := self.func.emit(self.cur, MOP_LIST_LEN, TY_INT, lv, 0, span.clone())
	one_idx := self.func.add_int(1)
	one := self.func.emit(self.cur, MOP_ICONST, TY_INT, one_idx, 0, span.clone())
	init_i := self.func.emit(self.cur, MOP_SUB_CHK, TY_INT, ln, one, span.clone())
	idx_loc := self.func.add_local(TY_INT)
	_si := self.func.emit(
		self.cur,
		MOP_LOCAL_STORE,
		TY_VOID,
		idx_loc,
		init_i,
		span.clone(),
	)
	head_blk := self.func.new_block()
	body_blk := self.func.new_block()
	done_blk := self.func.new_block()
	self.func.terminate(self.cur, MOP_JMP, head_blk, 0, span.clone())
	self.cur = head_blk

	iv := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, span.clone())
	zero_idx := self.func.add_int(0)
	zero := self.func.emit(self.cur, MOP_ICONST, TY_INT, zero_idx, 0, span.clone())
	cond := self.func.emit(self.cur, MOP_CMP_GE, TY_BOOL, iv, zero, span.clone())
	bex := self.func.push_extra(body_blk)
	_e := self.func.push_extra(done_blk)
	self.func.terminate(self.cur, MOP_BRIF, cond, bex, span.clone())
	self.cur = body_blk

	lv_b := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
	iv_b := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, span.clone())
	ev := self.func.emit(self.cur, MOP_LIST_GET, et, lv_b, iv_b, span.clone())
	eloc := self.func.add_local(et)
	_se := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, eloc, ev, span.clone())
	self.emit_close_temp(hir, et, eloc, span.clone(), depth + 1)

	iv_n := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, span.clone())
	one_b := self.func.emit(self.cur, MOP_ICONST, TY_INT, one_idx, 0, span.clone())
	dec := self.func.emit(self.cur, MOP_SUB_CHK, TY_INT, iv_n, one_b, span.clone())
	_sd := self.func.emit(
		self.cur,
		MOP_LOCAL_STORE,
		TY_VOID,
		idx_loc,
		dec,
		span.clone(),
	)
	self.func.terminate(self.cur, MOP_JMP, head_blk, 0, span.clone())
	self.cur = done_blk

	lv_d := self.func.emit(self.cur, MOP_LOCAL_ADDR, TY_INT, loc, 0, span.clone())
	_fr := self.func.emit(self.cur, MOP_LIST_FREE_RAW, TY_VOID, lv_d, 0, span)
}

fn var LowerFn.emit_close_nullable_temp(
	hir HirModule,
	ty,
	loc UInt32,
	move span Span,
	depth Int,
) Void {
	inner := ty - MIR_TY_NULLABLE_BASE
	nv := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
	ok := self.func.emit(self.cur, MOP_IS_NOT_NULL, TY_BOOL, nv, 0, span.clone())
	some_blk := self.func.new_block()
	done_blk := self.func.new_block()
	bex := self.func.push_extra(some_blk)
	_e := self.func.push_extra(done_blk)
	self.func.terminate(self.cur, MOP_BRIF, ok, bex, span.clone())
	self.cur = some_blk

	nv_s := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
	unw := self.func.emit(self.cur, MOP_NULLABLE_UNWRAP, inner, nv_s, 0, span.clone())
	uloc := self.func.add_local(inner)
	_su := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, uloc, unw, span.clone())
	self.emit_close_temp(hir, inner, uloc, span.clone(), depth + 1)
	self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span)
	self.cur = done_blk
}

fn var LowerFn.emit_close_result_temp(
	hir HirModule,
	ty,
	loc UInt32,
	move span Span,
	depth Int,
) Void {
	ri := (ty - MIR_TY_RESULT_BASE).to_int()
	if ri >= hir.result_oks.length() { return }

	ok_ty := hir.result_oks[ri]
	err_ty := hir.result_errs[ri]
	rv := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
	is_ok := self.func.emit(self.cur, MOP_RES_IS_OK, TY_BOOL, rv, 0, span.clone())
	ok_blk := self.func.new_block()
	err_blk := self.func.new_block()
	done_blk := self.func.new_block()
	bex := self.func.push_extra(ok_blk)
	_e := self.func.push_extra(err_blk)
	self.func.terminate(self.cur, MOP_BRIF, is_ok, bex, span.clone())
	self.cur = ok_blk

	rv_o := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
	ov := self.func.emit(self.cur, MOP_RES_UNWRAP_OK, ok_ty, rv_o, 0, span.clone())
	oloc := self.func.add_local(ok_ty)
	_so := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, oloc, ov, span.clone())

	if type_has_close(hir, self.shared.close_fns, ok_ty, depth + 1) {
		self.emit_close_temp(hir, ok_ty, oloc, span.clone(), depth + 1)
	} else {
		_do := self.func.emit(self.cur, MOP_DROP, ok_ty, oloc, MIR_NONE, span.clone())
	}

	self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span.clone())
	self.cur = err_blk

	rv_e := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
	ev := self.func.emit(self.cur, MOP_RES_UNWRAP_ERR, err_ty, rv_e, 0, span.clone())
	eloc := self.func.add_local(err_ty)
	_se := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, eloc, ev, span.clone())

	if type_has_close(hir, self.shared.close_fns, err_ty, depth + 1) {
		self.emit_close_temp(hir, err_ty, eloc, span.clone(), depth + 1)
	} else {
		_de := self.func.emit(self.cur, MOP_DROP, err_ty, eloc, MIR_NONE, span.clone())
	}

	self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span)
	self.cur = done_blk
}

fn var LowerFn.emit_close_map_temp(
	hir HirModule,
	ty,
	loc UInt32,
	move span Span,
	depth Int,
) Void {
	mi := (ty - MIR_TY_MAP_BASE).to_int()

	if mi >= hir.map_vals.length() {
		_d := self.func.emit(self.cur, MOP_DROP, ty, loc, MIR_NONE, span)
		return
	}

	vt := hir.map_vals[mi]
	vlty := find_list_ty(hir, vt)

	if vlty == TY_VOID {
		_d := self.func.emit(self.cur, MOP_DROP, ty, loc, MIR_NONE, span)
		return
	}

	mp := self.func.emit(self.cur, MOP_LOCAL_ADDR, ty, loc, 0, span.clone())
	taken := self.func.emit(self.cur, MOP_MAP_CLEAR, vlty, mp, 0, span.clone())
	tk_loc := self.func.add_local(vlty)
	_st := self.func.emit(
		self.cur,
		MOP_LOCAL_STORE,
		TY_VOID,
		tk_loc,
		taken,
		span.clone(),
	)
	self.emit_close_list_temp(hir, vlty, tk_loc, span, depth)
}

fn var LowerFn.emit_list_set_node(hir HirModule, node UInt32, move span Span) Void {
	pv := self.lower_expr(hir, hir.lhs(node))
	ex := hir.rhs(node).to_int()
	lty := hir.ty(hir.lhs(node))
	elem_ty := if lty >= MIR_TY_LIST_BASE and lty < MIR_TY_MAP_BASE {
		hir.list_elems[(lty - MIR_TY_LIST_BASE).to_int()]
	} else {
		TY_VOID
	}
	iv := self.lower_expr_as(hir, hir.extra[ex], TY_INT)
	vv := self.lower_expr_as(hir, hir.extra[ex + 1], elem_ty)

	if is_hir_c_array(hir, lty) {
		st := hir.structs[(lty - MIR_TY_STRUCT_BASE).to_int()]
		self.c_array_bounds_check(iv, st.c_array_len.to_int(), span.clone())

		arr := self.func.emit(self.cur, MOP_PTR_LOAD, lty, pv, 0, span.clone())
		slot := self.c_zeroed_slot(hir, lty, span.clone())
		_s0 := self.func.emit(self.cur, MOP_C_STORE, TY_VOID, slot, arr, span.clone())
		eptr := self.c_array_elem_addr(hir, slot, iv, st.c_array_elem, span.clone())
		_s1 := self.func.emit(self.cur, MOP_C_STORE, TY_VOID, eptr, vv, span.clone())
		updated := self.func.emit(self.cur, MOP_C_LOAD, lty, slot, 0, span.clone())
		_s2 := self.func.emit(self.cur, MOP_PTR_STORE, TY_VOID, pv, updated, span)
		return
	}

	ety := if lty >= MIR_TY_LIST_BASE and lty < MIR_TY_MAP_BASE {
		hir.list_elems[(lty - MIR_TY_LIST_BASE).to_int()]
	} else {
		TY_VOID
	}
	is_raw := hir.raw_list_sets.contains(node)
	has_close := (
		not is_raw
		and ety != TY_VOID
		and type_has_close(hir, self.shared.close_fns, ety, 0)
	)
	needs_drop := (
		not is_raw
		and self.drops_enabled
		and (
			ety == MIR_TY_STRING
			or mir_is_bytes(ety)
			or ety >= MIR_TY_STRUCT_BASE
		)
	)
	mex := self.func.push_extra(iv)
	_v := self.func.push_extra(vv)
	incoming_mark := self.pend_local.length()

	if has_close or needs_drop {
		v_loc := self.func.add_local(ety)
		_vs := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			v_loc,
			vv,
			span.clone(),
		)
		self.pend_local.append(v_loc)
		self.pend_ty.append(ety)
		self.pend_flag.append(MIR_NONE)
	}

	if has_close or needs_drop {
		old := self.func.emit(self.cur, MOP_LIST_SET, ety, pv, mex, span.clone())
		_ac := self.after_call(hir, node, old, span.clone())
		self.forget_temps(incoming_mark)

		old_loc := self.func.add_local(ety)
		_os := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			old_loc,
			old,
			span.clone(),
		)

		if has_close {
			self.emit_close_temp(hir, ety, old_loc, span, 0)
		} else {
			_d := self.func.emit(self.cur, MOP_DROP, ety, old_loc, MIR_NONE, span)
		}
	} else {
		_s := self.func.emit(self.cur, MOP_LIST_SET, TY_VOID, pv, mex, span.clone())
		_ac := self.after_call(hir, node, MIR_NONE, span)
	}
}

// Closes (and drops remaining unclosed storage of) a resource-containing temporary in
// `loc` of type `ty`.
fn var LowerFn.emit_close_temp(
	hir HirModule,
	ty,
	loc UInt32,
	move span Span,
	depth Int,
) Void {
	if depth >= 8 { return }

	cfid := self.shared.close_fns.get(ty)

	if cfid != null {
		self.emit_close_direct_temp(hir, cfid, ty, loc, span)
		return
	}

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		self.emit_close_struct_temp(hir, ty, loc, span, depth)
		return
	}

	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		self.emit_close_list_temp(hir, ty, loc, span, depth)
		return
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		self.emit_close_nullable_temp(hir, ty, loc, span, depth)
		return
	}

	if ty >= MIR_TY_RESULT_BASE {
		self.emit_close_result_temp(hir, ty, loc, span, depth)
		return
	}

	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_PROMISE_BASE {
		self.emit_close_map_temp(hir, ty, loc, span, depth)
		return
	}

	_d := self.func.emit(self.cur, MOP_DROP, ty, loc, MIR_NONE, span)
}

// Drops (or closes) only the owned `Err` payload of a borrowed-Ok `Result` (`&T!`),
// leaving the borrowed `Ok` branch untouched.
fn var LowerFn.emit_drop_result_err_only(
	hir HirModule,
	ty,
	loc,
	flag UInt32,
	move span Span,
) Void {
	if ty < MIR_TY_RESULT_BASE { return }

	ri := (ty - MIR_TY_RESULT_BASE).to_int()
	if ri >= hir.result_errs.length() { return }

	err_ty := hir.result_errs[ri]
	var outer_done UInt32 = MIR_NONE

	if flag != MIR_NONE {
		run_blk := self.func.new_block()
		outer_done = self.func.new_block()

		live := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_BOOL, flag, 0, span.clone())
		bex := self.func.push_extra(run_blk)
		_e := self.func.push_extra(outer_done)
		self.func.terminate(self.cur, MOP_BRIF, live, bex, span.clone())
		self.cur = run_blk

		f0 := self.func.emit(self.cur, MOP_BCONST, TY_BOOL, 0, 0, span.clone())
		_cf := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			flag,
			f0,
			span.clone(),
		)
	}

	rv := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, loc, 0, span.clone())
	is_ok := self.func.emit(self.cur, MOP_RES_IS_OK, TY_BOOL, rv, 0, span.clone())
	err_blk := self.func.new_block()
	done_blk := if outer_done != MIR_NONE { outer_done } else { self.func.new_block() }
	rbex := self.func.push_extra(done_blk)
	_re := self.func.push_extra(err_blk)
	self.func.terminate(self.cur, MOP_BRIF, is_ok, rbex, span.clone())
	self.cur = err_blk

	ev := self.func.emit(self.cur, MOP_RES_UNWRAP_ERR, err_ty, rv, 0, span.clone())
	eloc := self.func.add_local(err_ty)
	_es := self.func.emit(self.cur, MOP_LOCAL_STORE, TY_VOID, eloc, ev, span.clone())

	if type_has_close(hir, self.shared.close_fns, err_ty, 0) {
		self.emit_close_temp(hir, err_ty, eloc, span.clone(), 0)
	} else {
		_ed := self.func.emit(self.cur, MOP_DROP, err_ty, eloc, MIR_NONE, span.clone())
	}

	if not self.func.is_terminated(self.cur) {
		self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span)
	}
	self.cur = done_blk
}

// Drops (or closes, for resource values), last made first, the temporaries made since
// `mark` except the last `keep`, which the path leaving the statement early does not own.
fn var LowerFn.release_temps(hir HirModule, mark, keep Int, move span Span) Void {
	var at = self.pend_local.length() - keep

	while at > mark {
		at -= 1

		loc := self.pend_local[at]
		ty := self.pend_ty[at]
		flag := self.pend_flag[at]

		if self.err_only_temp_locs.contains(loc) {
			self.emit_drop_result_err_only(hir, ty, loc, flag, span.clone())
			continue
		}

		if not type_has_close(hir, self.shared.close_fns, ty, 0) {
			_d := self.func.emit(self.cur, MOP_DROP, ty, loc, flag, span.clone())
			continue
		}

		var done_blk UInt32 = MIR_NONE

		if flag != MIR_NONE {
			run_blk := self.func.new_block()
			done_blk = self.func.new_block()

			live := self.func.emit(
				self.cur,
				MOP_LOCAL_LOAD,
				TY_BOOL,
				flag,
				0,
				span.clone(),
			)
			bex := self.func.push_extra(run_blk)
			_e := self.func.push_extra(done_blk)
			self.func.terminate(self.cur, MOP_BRIF, live, bex, span.clone())
			self.cur = run_blk

			f0 := self.func.emit(self.cur, MOP_BCONST, TY_BOOL, 0, 0, span.clone())
			_cf := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				flag,
				f0,
				span.clone(),
			)
		}

		self.emit_close_temp(hir, ty, loc, span.clone(), 0)

		if done_blk != MIR_NONE {
			self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span.clone())
			self.cur = done_blk
		}
	}
}

// Drops the temporaries made since `mark`: their expression is done.
fn var LowerFn.drop_temps(hir HirModule, mark Int, move span Span) Void {
	if not self.func.is_terminated(self.cur) {
		self.release_temps(hir, mark, 0, span)
	}
	self.forget_temps(mark)
}

fn var LowerFn.lower_expr_node(hir HirModule, node UInt32) UInt32 {
	if node == HIR_NONE { return MIR_NONE }

	tag := hir.tag(node)
	ty := hir.ty(node)
	span := hir.span(node).clone()

	if tag == HK_BLOCK {
		ex := hir.lhs(node).to_int()
		count := hir.rhs(node).to_int()
		mark := self.pend_local.length()
		var last_mark = mark
		var last = MIR_NONE

		for i in 0..count {
			if self.func.is_terminated(self.cur) { break }

			st := hir.extra[ex + i]

			if i + 1 == count and hir.tag(st) == HK_EXPR_STMT {
				last_mark = self.pend_local.length()
				last = self.lower_expr(hir, hir.lhs(st))
			} else if i + 1 == count and ty != TY_VOID {
				last_mark = self.pend_local.length()
				last = self.lower_expr(hir, st)
			} else {
				self.lower_stmt(hir, st, keep_temps: true)
				last_mark = self.pend_local.length()
			}
		}

		if not self.func.is_terminated(self.cur) {
			self.emit_drops_for(hir, node, false, span.clone())
			self.emit_close_drops(hir, node, span.clone())

			var tail_borrows_temp = false

			if count > 0 and ty != TY_VOID {
				var tail_node = hir.extra[ex + count - 1]
				if hir.tag(tail_node) == HK_EXPR_STMT {
					tail_node = hir.lhs(tail_node)
				}

				while true {
					ut := hir.tag(tail_node)

					if ut == HK_INLINE_SCOPE {
						tail_node = hir.rhs(tail_node)
					} else if ut == HK_BLOCK and hir.rhs(tail_node) > 0 {
						bex := hir.lhs(tail_node).to_int()
						bcnt := hir.rhs(tail_node).to_int()
						tail_node = hir.extra[bex + bcnt - 1]
					} else if (
						ut == HK_EXPR_STMT
						or ut == HK_RES_UNWRAP_OK
						or ut == HK_RES_UNWRAP_ERR
						or ut == HK_NULLABLE_UNWRAP
						or ut == HK_FIELD_GET
						or ut == HK_ENUM_FIELD
					) {
						tail_node = hir.lhs(tail_node)
					} else {
						break
					}
				}

				ttag := hir.tag(tail_node)

				if ttag == HK_LOCAL_GET or ttag == HK_LOCAL_ADDR {
					lid := hir.lhs(tail_node).to_int()
					if (lid < self.owner_locals.length() and not self.owner_locals[lid]) {
						tail_borrows_temp = true
					}
				}
			}

			if not tail_borrows_temp {
				keep := self.pend_local.length() - last_mark
				self.release_temps(hir, mark, keep, span)

				var kept_locals = List[UInt32]()
				var kept_tys = List[UInt32]()
				var kept_flags = List[UInt32]()

				for k in last_mark..self.pend_local.length() {
					kept_locals.append(self.pend_local[k])
					kept_tys.append(self.pend_ty[k])
					kept_flags.append(self.pend_flag[k])
				}

				self.forget_temps(mark)

				for k in 0..kept_locals.length() {
					self.pend_local.append(kept_locals[k])
					self.pend_ty.append(kept_tys[k])
					self.pend_flag.append(kept_flags[k])
				}
			}
		}

		return last
	}

	if tag == HK_INT_LIT {
		val := hir.ints[hir.lhs(node).to_int()]
		idx := self.func.add_int(val)
		return self.func.emit(self.cur, MOP_ICONST, ty, idx, 0, span)
	}

	if tag == HK_BOOL_LIT {
		return self.func.emit(self.cur, MOP_BCONST, ty, hir.lhs(node), 0, span)
	}

	if tag == HK_LOCAL_GET {
		lid := hir.lhs(node)
		v := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, lid, 0, span.clone())

		if self.move_nodes.contains(node) {
			target := self.move_targets.get(node) or lid
			self.set_place_flags(target, false, span.clone())
		}

		return self.keep_copy(node, v, span)
	}

	if tag == HK_LOCAL_ADDR {
		return self.func.emit(self.cur, MOP_LOCAL_ADDR, ty, hir.lhs(node), 0, span)
	}

	if tag == HK_NEG_CHECKED {
		v := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_NEG_CHK, ty, v, 0, span)
	}

	if tag == HK_NOT {
		v := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_NOT, ty, v, 0, span)
	}

	if tag == HK_AND or tag == HK_OR {
		lv := self.lower_expr(hir, hir.lhs(node))
		res_loc := self.func.add_local(TY_BOOL)
		_st0 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			res_loc,
			lv,
			span.clone(),
		)
		rhs_blk := self.func.new_block()
		done_blk := self.func.new_block()
		var b_true = rhs_blk
		var b_false = done_blk

		if tag == HK_OR {
			b_true = done_blk
			b_false = rhs_blk
		}

		bex := self.func.push_extra(b_true)
		_b2 := self.func.push_extra(b_false)
		self.func.terminate(self.cur, MOP_BRIF, lv, bex, span.clone())
		self.cur = rhs_blk

		rhs_mark := self.pend_local.length()
		rv := self.lower_expr(hir, hir.rhs(node))
		self.drop_temps(hir, rhs_mark, span.clone())

		if not self.func.is_terminated(self.cur) {
			_st1 := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				res_loc,
				rv,
				span.clone(),
			)
			self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span.clone())
		}

		self.cur = done_blk
		return self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_BOOL, res_loc, 0, span)
	}

	if tag == HK_CAST {
		v := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_CAST, ty, v, 0, span)
	}

	if tag == HK_NULL {
		return self.func.emit(self.cur, MOP_NULL, ty, 0, 0, span)
	}

	if tag == HK_NULLABLE_WRAP {
		v := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_NULLABLE_WRAP, ty, v, 0, span)
	}

	if tag == HK_IS_NOT_NULL {
		v := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_IS_NOT_NULL, ty, v, 0, span)
	}

	if tag == HK_NULLABLE_UNWRAP {
		v := self.lower_expr(hir, hir.lhs(node))
		res := self.func.emit(self.cur, MOP_NULLABLE_UNWRAP, ty, v, 0, span.clone())
		self.clear_move_flag(hir, node, span)
		return res
	}

	if tag == HK_NULLABLE_OR {
		lhs_h := hir.lhs(node)
		rhs_h := hir.rhs(node)
		is_res := mir_is_result(hir.ty(lhs_h))
		opt_v := self.lower_expr(hir, lhs_h)
		chk_op := if is_res { MOP_RES_IS_OK } else { MOP_IS_NOT_NULL }
		unw_op := if is_res { MOP_RES_UNWRAP_OK } else { MOP_NULLABLE_UNWRAP }
		is_s := self.func.emit(self.cur, chk_op, TY_BOOL, opt_v, 0, span.clone())
		res_loc := self.func.add_local(ty)
		some_blk := self.func.new_block()
		none_blk := self.func.new_block()
		merge_blk := self.func.new_block()
		bex := self.func.push_extra(some_blk)
		_b2 := self.func.push_extra(none_blk)
		self.func.terminate(self.cur, MOP_BRIF, is_s, bex, span.clone())
		self.cur = some_blk

		var unw = self.func.emit(self.cur, unw_op, ty, opt_v, 0, span.clone())
		unw = self.own_iface_val(hir, lhs_h, unw, ty, span.clone())

		_s0 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			res_loc,
			unw,
			span.clone(),
		)
		some_end := self.cur
		self.cur = none_blk

		// When `lhs` is an owned fresh `Result` not already tracked as a temp, its
		// `Error` payload is not moved into `res_loc` and must be dropped on `none_blk`.
		if (
			self.drops_enabled
			and is_res
			and not self.temp_nodes.contains(lhs_h)
			and not self.err_only_temps.contains(lhs_h)
			and hir.tag(lhs_h) != HK_LOCAL_GET
			and hir.tag(lhs_h) != HK_FIELD_GET
			and hir.tag(lhs_h) != HK_LIST_GET
		) {
			err_loc := self.func.add_local(hir.ty(lhs_h))
			_se := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				err_loc,
				opt_v,
				span.clone(),
			)
			_de := self.func.emit(
				self.cur,
				MOP_DROP,
				hir.ty(lhs_h),
				err_loc,
				MIR_NONE,
				span.clone(),
			)
		}

		none_mark := self.pend_local.length()
		fb := self.lower_expr(hir, rhs_h)
		rhs_tail := branch_tail_node(hir, rhs_h)
		rhs_kept := (
			self.drops_enabled
			and not self.func.is_terminated(self.cur)
			and self.pend_local.length() > none_mark
			and rhs_tail != HIR_NONE
			and (
				self.temp_nodes.contains(rhs_tail)
				or hir.tag(rhs_tail) == HK_IF
				or hir.tag(rhs_tail) == HK_NULLABLE_OR
			)
		)

		if not self.func.is_terminated(self.cur) {
			fb_owned := self.own_iface_val(hir, rhs_h, fb, ty, span.clone())
			_s1 := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				res_loc,
				fb_owned,
				span.clone(),
			)
			self.release_temps(
				hir,
				none_mark,
				if rhs_kept { 1 } else { 0 },
				span.clone(),
			)
		}

		self.forget_temps(none_mark)

		none_end := self.cur

		if rhs_kept {
			flag_loc := self.func.add_local(TY_BOOL)
			self.cur = some_end

			f0 := self.func.emit(self.cur, MOP_BCONST, TY_BOOL, 0, 0, span.clone())
			_sf0 := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				flag_loc,
				f0,
				span.clone(),
			)
			self.func.terminate(self.cur, MOP_JMP, merge_blk, 0, span.clone())
			self.cur = none_end

			if not self.func.is_terminated(self.cur) {
				f1 := self.func.emit(self.cur, MOP_BCONST, TY_BOOL, 1, 0, span.clone())
				_sf1 := self.func.emit(
					self.cur,
					MOP_LOCAL_STORE,
					TY_VOID,
					flag_loc,
					f1,
					span.clone(),
				)
				self.func.terminate(self.cur, MOP_JMP, merge_blk, 0, span.clone())
			}

			self.cur = merge_blk
			self.pend_local.append(res_loc)
			self.pend_ty.append(ty)
			self.pend_flag.append(flag_loc)
		} else {
			self.cur = some_end
			self.func.terminate(self.cur, MOP_JMP, merge_blk, 0, span.clone())
			self.cur = none_end
			if not self.func.is_terminated(self.cur) {
				self.func.terminate(self.cur, MOP_JMP, merge_blk, 0, span.clone())
			}
			self.cur = merge_blk
		}

		return self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, res_loc, 0, span)
	}

	if tag == HK_ENUM_INIT {
		eid := hir.lhs(node)
		ex := hir.rhs(node).to_int()
		tag_idx := hir.extra[ex]
		argc := hir.extra[ex + 1].to_int()
		var vals = List[UInt32]()
		var fi = 0

		while fi < argc {
			vals.append(self.lower_expr(hir, hir.extra[ex + 2 + fi]))
			fi += 1
		}

		mex := self.func.push_extra(tag_idx)
		_ac := self.func.push_extra(vals.length().to_uint32() or 0)
		for v in vals { _p := self.func.push_extra(v) }
		return self.func.emit(self.cur, MOP_ENUM_INIT, ty, eid, mex, span)
	}

	if tag == HK_ENUM_TAG {
		v := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_ENUM_TAG, ty, v, 0, span)
	}

	if tag == HK_ENUM_FIELD {
		v := self.lower_expr(hir, hir.lhs(node))
		res := self.func.emit(
			self.cur,
			MOP_ENUM_FIELD,
			ty,
			v,
			hir.rhs(node),
			span.clone(),
		)
		self.clear_move_flag(hir, node, span)
		return res
	}

	if tag == HK_RES_OK {
		v := if hir.lhs(node) != HIR_NONE {
			self.lower_expr(hir, hir.lhs(node))
		} else {
			MIR_NONE
		}
		return self.func.emit(self.cur, MOP_RES_OK, ty, v, 0, span)
	}

	if tag == HK_RES_ERR {
		v := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_RES_ERR, ty, v, 0, span)
	}

	if tag == HK_RES_IS_OK {
		v := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_RES_IS_OK, ty, v, 0, span)
	}

	if tag == HK_RES_UNWRAP_OK {
		v := self.lower_expr(hir, hir.lhs(node))
		res := self.func.emit(self.cur, MOP_RES_UNWRAP_OK, ty, v, 0, span.clone())
		self.clear_move_flag(hir, node, span)
		return res
	}

	if tag == HK_RES_UNWRAP_ERR {
		v := self.lower_expr(hir, hir.lhs(node))
		res := self.func.emit(self.cur, MOP_RES_UNWRAP_ERR, ty, v, 0, span.clone())
		self.clear_move_flag(hir, node, span)
		return res
	}

	if tag == HK_TRY {
		try_mark := self.pend_local.length()
		rv := self.lower_expr(hir, hir.lhs(node))

		// The error moves out of the result, so the result's own temporary stays out of
		// the drops on the error path. Only skip the top pending temp when `lhs` itself
		// registered one; earlier entries belong to sub-expression temporaries (such as
		// borrowed call arguments) that must still close and drop on early error
		// return.
		owned := if (
			self.temp_nodes.contains(hir.lhs(node))
			and self.pend_local.length() > try_mark
		) { 1 } else { 0 }
		is_ok := self.func.emit(self.cur, MOP_RES_IS_OK, TY_BOOL, rv, 0, span.clone())
		ok_blk := self.func.new_block()
		err_blk := self.func.new_block()
		bex := self.func.push_extra(ok_blk)
		_b2 := self.func.push_extra(err_blk)
		self.func.terminate(self.cur, MOP_BRIF, is_ok, bex, span.clone())
		self.cur = err_blk

		rty := hir.ty(hir.lhs(node))
		var err_ty = TY_STRING

		if mir_is_result(rty) {
			idx := (rty - MIR_TY_RESULT_BASE).to_int()
			if idx < hir.result_errs.length() { err_ty = hir.result_errs[idx] }
		}

		ev := self.func.emit(self.cur, MOP_RES_UNWRAP_ERR, err_ty, rv, 0, span.clone())
		er := self.func.emit(
			self.cur,
			MOP_RES_ERR,
			self.func.ret_type,
			ev,
			0,
			span.clone(),
		)
		self.release_temps(hir, 0, owned, span.clone())
		self.emit_drops_for(hir, node, false, span.clone(), run_closes: true)

		var ofi = self.owned_for_loops.length() - 1

		while ofi >= 0 {
			ofl := self.owned_for_loops[ofi]
			self.emit_owned_for_cleanup(hir, ofl, span.clone())
			ofi -= 1
		}

		self.emit_ret_with_close_err(er, span.clone())
		self.cur = ok_blk
		if ty == TY_VOID { return MIR_NONE }

		return self.func.emit(self.cur, MOP_RES_UNWRAP_OK, ty, rv, 0, span)
	}

	if tag == HK_MATCH {
		return self.lower_match(hir, node, ty, span)
	}

	if (
		tag == HK_STR_CONCAT
		or tag == HK_STR_EQ
		or tag == HK_STR_CONTAINS
		or tag == HK_STR_STARTS_WITH
		or tag == HK_STR_ENDS_WITH
		or tag == HK_STR_SCALAR_TEXT
	) {
		lv := self.lower_expr(hir, hir.lhs(node))
		rv := self.lower_expr(hir, hir.rhs(node))
		op := if tag == HK_STR_CONCAT {
			MOP_STR_CONCAT
		} else if tag == HK_STR_EQ {
			MOP_STR_EQ
		} else if tag == HK_STR_CONTAINS {
			MOP_STR_CONTAINS
		} else if tag == HK_STR_STARTS_WITH {
			MOP_STR_STARTS_WITH
		} else if tag == HK_STR_SCALAR_TEXT {
			MOP_STR_SCALAR_TEXT
		} else {
			MOP_STR_ENDS_WITH
		}
		return self.func.emit(self.cur, op, ty, lv, rv, span)
	}

	if tag == HK_IFACE_TO_STRING {
		iv := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(
			self.cur,
			MOP_IFACE_TO_STRING,
			ty,
			iv,
			hir.rhs(node),
			span,
		)
	}

	if (
		tag == HK_STR_LEN
		or tag == HK_STR_IS_EMPTY
		or tag == HK_STR_CLONE
		or tag == HK_INT_TO_STR
		or tag == HK_FLOAT_TO_STR
	) {
		v := self.lower_expr(hir, hir.lhs(node))
		op := if tag == HK_STR_LEN {
			MOP_STR_LEN
		} else if tag == HK_STR_IS_EMPTY {
			MOP_STR_IS_EMPTY
		} else if tag == HK_STR_CLONE {
			MOP_STR_CLONE
		} else if tag == HK_FLOAT_TO_STR {
			MOP_FLOAT_TO_STR
		} else {
			MOP_INT_TO_STR
		}
		return self.func.emit(self.cur, op, ty, v, 0, span)
	}

	if tag == HK_STR_SLICE or tag == HK_STR_VIEW {
		sv := self.lower_expr(hir, hir.lhs(node))
		ex := hir.rhs(node).to_int()
		st_v := self.lower_expr(hir, hir.extra[ex])
		en_v := self.lower_expr(hir, hir.extra[ex + 1])
		mex := self.func.push_extra(st_v)
		_e := self.func.push_extra(en_v)
		op := if tag == HK_STR_VIEW { MOP_STR_VIEW } else { MOP_STR_SLICE }
		res := self.func.emit(self.cur, op, ty, sv, mex, span.clone())
		return self.keep_copy(node, res, span)
	}

	if tag == HK_LIST_NEW {
		if is_hir_c_array(hir, ty) {
			slot := self.c_zeroed_slot(hir, ty, span.clone())
			return self.func.emit(self.cur, MOP_C_LOAD, ty, slot, 0, span)
		}

		// `List[T](reserve: n)` starts with room for `n` items; no hint reserves nothing.
		hint := hir.lhs(node)
		if hint == HIR_NONE {
			return self.func.emit(self.cur, MOP_LIST_NEW, ty, 0, 0, span)
		}

		hv := self.lower_expr(hir, hint)
		cap := self.func.emit(
			self.cur,
			MOP_NULLABLE_UNWRAP,
			TY_INT,
			hv,
			0,
			span.clone(),
		)
		return self.func.emit(self.cur, MOP_LIST_NEW_CAP, ty, cap, 0, span)
	}

	if tag == HK_LIST_LIT {
		if is_hir_c_array(hir, ty) {
			st := hir.structs[(ty - MIR_TY_STRUCT_BASE).to_int()]
			ex := hir.lhs(node).to_int()
			cnt := hir.extra[ex].to_int()
			slot := self.c_zeroed_slot(hir, ty, span.clone())
			stride := c_elem_size(hir, st.c_array_elem)

			for i in 0..cnt {
				ev := self.lower_expr(hir, hir.extra[ex + 1 + i])
				off := self.c_int(i * stride, span.clone())
				addr := self.func.emit(
					self.cur,
					MOP_WRAP_ADD,
					TY_INT,
					slot,
					off,
					span.clone(),
				)
				_st := self.func.emit(
					self.cur,
					MOP_C_STORE,
					TY_VOID,
					addr,
					ev,
					span.clone(),
				)
			}

			return self.func.emit(self.cur, MOP_C_LOAD, ty, slot, 0, span)
		}

		ex := hir.lhs(node).to_int()
		cnt := hir.extra[ex].to_int()
		tmp := self.func.add_local(ty)
		empty_v := self.func.emit(self.cur, MOP_LIST_NEW, ty, 0, 0, span.clone())
		_s0 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			tmp,
			empty_v,
			span.clone(),
		)

		for i in 0..cnt {
			ev := self.lower_expr(hir, hir.extra[ex + 1 + i])
			pt := self.func.emit(self.cur, MOP_LOCAL_ADDR, ty, tmp, 0, span.clone())
			_ap := self.func.emit(
				self.cur,
				MOP_LIST_APPEND,
				TY_VOID,
				pt,
				ev,
				span.clone(),
			)
		}

		return self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, tmp, 0, span)
	}

	if tag == HK_LIST_APPEND {
		ptr_v := self.lower_expr(hir, hir.lhs(node))
		lty := hir.ty(hir.lhs(node))
		elem_ty := if lty >= MIR_TY_LIST_BASE and lty < MIR_TY_MAP_BASE {
			hir.list_elems[(lty - MIR_TY_LIST_BASE).to_int()]
		} else {
			TY_VOID
		}
		vv := self.keep_copy(
			node,
			self.lower_expr_as(hir, hir.rhs(node), elem_ty),
			span.clone(),
		)
		return self.func.emit(self.cur, MOP_LIST_APPEND, TY_VOID, ptr_v, vv, span)
	}

	if tag == HK_LIST_LEN {
		lv := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_LIST_LEN, TY_INT, lv, 0, span)
	}

	if tag == HK_LIST_GET {
		arr_ty := hir.ty(hir.lhs(node))

		if is_hir_c_array(hir, arr_ty) {
			st := hir.structs[(arr_ty - MIR_TY_STRUCT_BASE).to_int()]
			lv := self.lower_expr(hir, hir.lhs(node))
			iv := self.lower_expr(hir, hir.rhs(node))
			self.c_array_bounds_check(iv, st.c_array_len.to_int(), span.clone())

			slot := self.c_zeroed_slot(hir, arr_ty, span.clone())
			_s0 := self.func.emit(
				self.cur,
				MOP_C_STORE,
				TY_VOID,
				slot,
				lv,
				span.clone(),
			)
			eptr := self.c_array_elem_addr(hir, slot, iv, st.c_array_elem, span.clone())
			return self.func.emit(self.cur, MOP_C_LOAD, ty, eptr, 0, span)
		}

		var lv = self.const_list_view(hir, hir.lhs(node), span.clone())
		if lv == MIR_NONE {
			lv = self.lower_expr(hir, hir.lhs(node))
		}

		iv := self.lower_expr(hir, hir.rhs(node))
		res := self.func.emit(self.cur, MOP_LIST_GET, ty, lv, iv, span.clone())
		out := self.after_call(hir, node, res, span.clone())
		return self.keep_copy(node, out, span)
	}

	if tag == HK_LIST_CLEAR {
		ptr_v := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_LIST_CLEAR, TY_VOID, ptr_v, 0, span)
	}

	if tag == HK_LIST_POP {
		ptr_v := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_LIST_POP, ty, ptr_v, 0, span)
	}

	if tag == HK_STR_VIEW_BYTES {
		sv := self.lower_expr(hir, hir.lhs(node))
		res := self.func.emit(self.cur, MOP_STR_VIEW_BYTES, ty, sv, 0, span.clone())
		return self.keep_copy(node, res, span)
	}

	if tag == HK_STR_SPLIT {
		sv := self.lower_expr(hir, hir.lhs(node))
		sep_v := self.lower_expr(hir, hir.rhs(node))
		return self.func.emit(self.cur, MOP_STR_SPLIT, ty, sv, sep_v, span)
	}

	if tag == HK_STR_REPLACE {
		sv := self.lower_expr(hir, hir.lhs(node))
		ex := hir.rhs(node).to_int()
		old_v := self.lower_expr(hir, hir.extra[ex])
		new_v := self.lower_expr(hir, hir.extra[ex + 1])
		mex := self.func.push_extra(old_v)
		_e := self.func.push_extra(new_v)
		return self.func.emit(self.cur, MOP_STR_REPLACE, ty, sv, mex, span)
	}

	if tag == HK_STR_TRIM {
		sv := self.lower_expr(hir, hir.lhs(node))
		res := self.func.emit(self.cur, MOP_STR_TRIM, ty, sv, 0, span.clone())
		return self.keep_copy(node, res, span)
	}

	if tag == HK_INT_TO_U32 {
		iv := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_INT_TO_U32, ty, iv, 0, span)
	}

	if tag == HK_FIELD_ADDR {
		bp := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_FIELD_ADDR, ty, bp, hir.rhs(node), span)
	}

	if tag == HK_LIST_ELEM_ADDR {
		lp := self.lower_expr(hir, hir.lhs(node))
		iv := self.lower_expr(hir, hir.rhs(node))
		return self.func.emit(self.cur, MOP_LIST_ELEM_ADDR, ty, lp, iv, span)
	}

	if tag == HK_MAP_ELEM_ADDR {
		mp := self.lower_expr(hir, hir.lhs(node))
		kv := self.lower_expr(hir, hir.rhs(node))
		return self.func.emit(self.cur, MOP_MAP_ELEM_ADDR, ty, mp, kv, span)
	}

	if tag == HK_LIST_JOIN {
		lv := self.lower_expr(hir, hir.lhs(node))
		sv := self.lower_expr(hir, hir.rhs(node))
		return self.func.emit(self.cur, MOP_LIST_JOIN, ty, lv, sv, span)
	}

	if tag == HK_INLINE_SCOPE {
		sc := hir.inline_scopes[hir.lhs(node).to_int()]
		prev := self.cur_scope
		self.func.scopes.append(
			MirScope(
				name: sc.name.clone(),
				file: sc.file,
				parent: prev,
				call: sc.call.clone(),
			)
		)

		scope_id := self.func.scopes.length().to_uint32() or 0
		self.cur_scope = scope_id

		saved_stmt_span := self.stmt_span.clone()
		self.stmt_span = span_none()

		start_inst := self.func.ops.length()
		v := self.lower_expr(hir, hir.rhs(node))
		end_inst := self.func.ops.length()

		for k in start_inst..end_inst {
			kid := k.to_uint32() or 0
			if mir_scope_of(self.func, kid) == 0 {
				self.func.set_scope(kid, scope_id)
			}
		}

		self.stmt_span = saved_stmt_span
		self.cur_scope = prev
		return v
	}

	if tag == HK_VALUE_CLONE {
		v := self.lower_expr(hir, hir.lhs(node))

		// A scalar is its own copy.
		if ty != MIR_TY_STRING and not mir_is_bytes(ty) and ty < MIR_TY_STRUCT_BASE { return v }

		return self.func.emit(self.cur, MOP_VALUE_COPY, ty, v, 0, span)
	}

	if tag == HK_LIST_CLONE {
		lv := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_LIST_CLONE, ty, lv, 0, span)
	}

	if tag == HK_LIST_EXTEND {
		ptr_v := self.lower_expr(hir, hir.lhs(node))
		ov := self.lower_expr(hir, hir.rhs(node))
		return self.func.emit(self.cur, MOP_LIST_EXTEND, TY_VOID, ptr_v, ov, span)
	}

	if tag == HK_LIST_MAP or tag == HK_LIST_FILTER {
		item_loc := hir.lhs(node)
		ex := hir.rhs(node).to_int()
		list_h := hir.extra[ex]
		body_h := hir.extra[ex + 1]
		list_ty := hir.ty(list_h)
		list_v := self.lower_expr(hir, list_h)
		list_loc := self.func.add_local(list_ty)
		_sl := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			list_loc,
			list_v,
			span.clone(),
		)
		len_v := self.func.emit(self.cur, MOP_LIST_LEN, TY_INT, list_v, 0, span.clone())
		len_loc := self.func.add_local(TY_INT)
		_sn := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			len_loc,
			len_v,
			span.clone(),
		)
		out_loc := self.func.add_local(ty)
		empty_v := self.func.emit(self.cur, MOP_LIST_NEW, ty, 0, 0, span.clone())
		_so := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			out_loc,
			empty_v,
			span.clone(),
		)
		idx_loc := self.func.add_local(TY_INT)
		z_idx := self.func.add_int(0)
		z_val := self.func.emit(self.cur, MOP_ICONST, TY_INT, z_idx, 0, span.clone())
		_si := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			idx_loc,
			z_val,
			span.clone(),
		)
		head := self.func.new_block()
		body := self.func.new_block()
		step := self.func.new_block()
		exit := self.func.new_block()
		self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
		self.cur = head

		ci := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, span.clone())
		cl := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, len_loc, 0, span.clone())
		cond := self.func.emit(self.cur, MOP_CMP_LT, TY_BOOL, ci, cl, span.clone())
		bex := self.func.push_extra(body)
		_b2 := self.func.push_extra(exit)
		self.func.terminate(self.cur, MOP_BRIF, cond, bex, span.clone())
		self.cur = body

		lv := self.func.emit(
			self.cur,
			MOP_LOCAL_LOAD,
			list_ty,
			list_loc,
			0,
			span.clone(),
		)
		iv := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, span.clone())
		ety := self.func.local_types[item_loc.to_int()]
		elem := self.func.emit(self.cur, MOP_LIST_GET, ety, lv, iv, span.clone())
		_sv := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			item_loc,
			elem,
			span.clone(),
		)

		if tag == HK_LIST_MAP {
			rv := self.lower_branch_val(hir, body_h)
			optr := self.func.emit(
				self.cur,
				MOP_LOCAL_ADDR,
				ty,
				out_loc,
				0,
				span.clone(),
			)
			_ap := self.func.emit(
				self.cur,
				MOP_LIST_APPEND,
				TY_VOID,
				optr,
				rv,
				span.clone(),
			)
			self.func.terminate(self.cur, MOP_JMP, step, 0, span.clone())
		} else {
			keep := self.lower_branch_val(hir, body_h)
			keep_blk := self.func.new_block()
			kex := self.func.push_extra(keep_blk)
			_k2 := self.func.push_extra(step)
			self.func.terminate(self.cur, MOP_BRIF, keep, kex, span.clone())
			self.cur = keep_blk

			ev2 := self.func.emit(
				self.cur,
				MOP_LOCAL_LOAD,
				ety,
				item_loc,
				0,
				span.clone(),
			)

			// `item_loc` borrows from the source list; copy non-scalar elements so
			// `out_loc` owns its own copy when both lists are dropped.
			append_v := if (
				ety == MIR_TY_STRING
				or mir_is_bytes(ety)
				or ety >= MIR_TY_STRUCT_BASE
			) {
				self.func.emit(self.cur, MOP_VALUE_COPY, ety, ev2, 0, span.clone())
			} else {
				ev2
			}
			optr := self.func.emit(
				self.cur,
				MOP_LOCAL_ADDR,
				ty,
				out_loc,
				0,
				span.clone(),
			)
			_ap := self.func.emit(
				self.cur,
				MOP_LIST_APPEND,
				TY_VOID,
				optr,
				append_v,
				span.clone(),
			)
			self.func.terminate(self.cur, MOP_JMP, step, 0, span.clone())
		}

		self.cur = step

		si := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, span.clone())
		o_idx := self.func.add_int(1)
		one := self.func.emit(self.cur, MOP_ICONST, TY_INT, o_idx, 0, span.clone())
		nxt := self.func.emit(self.cur, MOP_ADD_CHK, TY_INT, si, one, span.clone())
		_sn2 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			idx_loc,
			nxt,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
		self.cur = exit
		return self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, out_loc, 0, span)
	}

	if tag == HK_RANGE_MAP {
		item_loc := hir.lhs(node)
		ex := hir.rhs(node).to_int()
		st_v := self.lower_expr(hir, hir.extra[ex])
		en_v := self.lower_expr(hir, hir.extra[ex + 1])
		body_h := hir.extra[ex + 2]
		end_loc := self.func.add_local(TY_INT)
		_s0 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			item_loc,
			st_v,
			span.clone(),
		)
		_s1 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			end_loc,
			en_v,
			span.clone(),
		)
		out_loc := self.func.add_local(ty)
		empty_v := self.func.emit(self.cur, MOP_LIST_NEW, ty, 0, 0, span.clone())
		_so := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			out_loc,
			empty_v,
			span.clone(),
		)
		head := self.func.new_block()
		body := self.func.new_block()
		exit := self.func.new_block()
		self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
		self.cur = head

		ci := self.func.emit(
			self.cur,
			MOP_LOCAL_LOAD,
			TY_INT,
			item_loc,
			0,
			span.clone(),
		)
		ce := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, end_loc, 0, span.clone())
		cond := self.func.emit(self.cur, MOP_CMP_LT, TY_BOOL, ci, ce, span.clone())
		bex := self.func.push_extra(body)
		_b2 := self.func.push_extra(exit)
		self.func.terminate(self.cur, MOP_BRIF, cond, bex, span.clone())
		self.cur = body

		rv := self.lower_branch_val(hir, body_h)
		optr := self.func.emit(self.cur, MOP_LOCAL_ADDR, ty, out_loc, 0, span.clone())
		_ap := self.func.emit(
			self.cur,
			MOP_LIST_APPEND,
			TY_VOID,
			optr,
			rv,
			span.clone(),
		)
		si := self.func.emit(
			self.cur,
			MOP_LOCAL_LOAD,
			TY_INT,
			item_loc,
			0,
			span.clone(),
		)
		o_idx := self.func.add_int(1)
		one := self.func.emit(self.cur, MOP_ICONST, TY_INT, o_idx, 0, span.clone())
		nxt := self.func.emit(self.cur, MOP_ADD_CHK, TY_INT, si, one, span.clone())
		_sn2 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			item_loc,
			nxt,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
		self.cur = exit
		return self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, out_loc, 0, span)
	}

	if tag == HK_MAP_NEW {
		return self.func.emit(self.cur, MOP_MAP_NEW, ty, 0, 0, span)
	}

	if tag == HK_MAP_SET {
		ptr_v := self.lower_expr(hir, hir.lhs(node))
		ex := hir.rhs(node).to_int()
		kv := self.keep_copy(node, self.lower_expr(hir, hir.extra[ex]), span.clone())
		vv := self.lower_expr(hir, hir.extra[ex + 1])
		mex := self.func.push_extra(kv)
		_v := self.func.push_extra(vv)
		mty := hir.ty(hir.lhs(node))

		if mty >= MIR_TY_MAP_BASE and mty < MIR_TY_RESULT_BASE {
			mi := (mty - MIR_TY_MAP_BASE).to_int()

			if mi < hir.map_vals.length() {
				vt := hir.map_vals[mi]
				vlty := find_list_ty(hir, vt)

				if vlty != TY_VOID and type_has_close(hir, self.shared.close_fns, vt, 0) {
					taken := self.func.emit(
						self.cur,
						MOP_MAP_SET,
						vlty,
						ptr_v,
						mex,
						span.clone(),
					)
					tk_loc := self.func.add_local(vlty)
					_st := self.func.emit(
						self.cur,
						MOP_LOCAL_STORE,
						TY_VOID,
						tk_loc,
						taken,
						span.clone(),
					)
					self.emit_close_list_temp(hir, vlty, tk_loc, span, 0)
					return MIR_NONE
				}
			}
		}

		return self.func.emit(self.cur, MOP_MAP_SET, TY_VOID, ptr_v, mex, span)
	}

	if tag == HK_MAP_UPDATE {
		ptr_v := self.lower_expr(hir, hir.lhs(node))
		ex := hir.rhs(node).to_int()
		kv := self.lower_expr(hir, hir.extra[ex])
		iv := self.lower_expr(hir, hir.extra[ex + 1])
		fv := self.lower_expr(hir, hir.extra[ex + 2])
		mex := self.func.push_extra(kv)
		_i := self.func.push_extra(iv)
		_f := self.func.push_extra(fv)
		return self.func.emit(self.cur, MOP_MAP_UPDATE, TY_VOID, ptr_v, mex, span)
	}

	if tag == HK_MAP_GET {
		mv := self.lower_expr(hir, hir.lhs(node))
		kv := self.lower_expr(hir, hir.rhs(node))
		res := self.func.emit(self.cur, MOP_MAP_GET, ty, mv, kv, span.clone())
		return self.keep_copy(node, res, span)
	}

	if tag == HK_MAP_CONTAINS {
		mv := self.lower_expr(hir, hir.lhs(node))
		kv := self.lower_expr(hir, hir.rhs(node))
		return self.func.emit(self.cur, MOP_MAP_CONTAINS, ty, mv, kv, span)
	}

	if (
		tag == HK_MAP_LEN
		or tag == HK_MAP_CLONE
		or tag == HK_MAP_KEYS
		or tag == HK_MAP_VALUES
	) {
		mv := self.lower_expr(hir, hir.lhs(node))
		op := if tag == HK_MAP_LEN {
			MOP_MAP_LEN
		} else if tag == HK_MAP_CLONE {
			MOP_MAP_CLONE
		} else if tag == HK_MAP_KEYS {
			MOP_MAP_KEYS
		} else {
			MOP_MAP_VALUES
		}
		return self.func.emit(self.cur, op, ty, mv, 0, span)
	}

	if tag == HK_MAP_CLEAR {
		ptr_v := self.lower_expr(hir, hir.lhs(node))
		mty := hir.ty(hir.lhs(node))

		if mty >= MIR_TY_MAP_BASE and mty < MIR_TY_RESULT_BASE {
			mi := (mty - MIR_TY_MAP_BASE).to_int()

			if mi < hir.map_vals.length() {
				vt := hir.map_vals[mi]
				vlty := find_list_ty(hir, vt)

				if vlty != TY_VOID and type_has_close(hir, self.shared.close_fns, vt, 0) {
					taken := self.func.emit(
						self.cur,
						MOP_MAP_CLEAR,
						vlty,
						ptr_v,
						0,
						span.clone(),
					)
					tk_loc := self.func.add_local(vlty)
					_st := self.func.emit(
						self.cur,
						MOP_LOCAL_STORE,
						TY_VOID,
						tk_loc,
						taken,
						span.clone(),
					)
					self.emit_close_list_temp(hir, vlty, tk_loc, span, 0)
					return MIR_NONE
				}
			}
		}

		return self.func.emit(self.cur, MOP_MAP_CLEAR, TY_VOID, ptr_v, 0, span)
	}

	if tag == HK_MAP_REMOVE {
		ptr_v := self.lower_expr(hir, hir.lhs(node))
		kv := self.lower_expr(hir, hir.rhs(node))
		mty := hir.ty(hir.lhs(node))

		if mty >= MIR_TY_MAP_BASE and mty < MIR_TY_RESULT_BASE {
			mi := (mty - MIR_TY_MAP_BASE).to_int()

			if mi < hir.map_vals.length() {
				vt := hir.map_vals[mi]
				vlty := find_list_ty(hir, vt)

				if vlty != TY_VOID and type_has_close(hir, self.shared.close_fns, vt, 0) {
					taken := self.func.emit(
						self.cur,
						MOP_MAP_REMOVE,
						vlty,
						ptr_v,
						kv,
						span.clone(),
					)
					tk_loc := self.func.add_local(vlty)
					_st := self.func.emit(
						self.cur,
						MOP_LOCAL_STORE,
						TY_VOID,
						tk_loc,
						taken,
						span.clone(),
					)
					self.emit_close_list_temp(hir, vlty, tk_loc, span, 0)
					return MIR_NONE
				}
			}
		}

		return self.func.emit(self.cur, MOP_MAP_REMOVE, TY_VOID, ptr_v, kv, span)
	}

	if tag == HK_BYTES_DECODE_UTF8 {
		bv := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_BYTES_DECODE_UTF8, ty, bv, 0, span)
	}

	if tag == HK_STR_PARSE_INT {
		sv := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_STR_PARSE_INT, ty, sv, 0, span)
	}

	if tag == HK_PROMISE_WAIT {
		pv := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_PROMISE_WAIT, ty, pv, 0, span)
	}

	if tag == HK_STR_LINES {
		sv := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_STR_LINES, ty, sv, 0, span)
	}

	if tag == HK_STR_LAST_INDEX_OF or tag == HK_STR_REPEAT {
		sv := self.lower_expr(hir, hir.lhs(node))
		rv := self.lower_expr(hir, hir.rhs(node))
		op := if tag == HK_STR_LAST_INDEX_OF {
			MOP_STR_LAST_INDEX_OF
		} else {
			MOP_STR_REPEAT
		}
		return self.func.emit(self.cur, op, ty, sv, rv, span)
	}

	if tag == HK_LIST_SORT {
		pv := self.lower_expr(hir, hir.lhs(node))
		return self.func.emit(self.cur, MOP_LIST_SORT, TY_VOID, pv, 0, span)
	}

	if tag == HK_STR_SCALAR_LEN or tag == HK_STR_LOWER {
		sv := self.lower_expr(hir, hir.lhs(node))
		op := if tag == HK_STR_SCALAR_LEN { MOP_STR_SCALAR_LEN } else { MOP_STR_LOWER }
		return self.func.emit(self.cur, op, ty, sv, 0, span)
	}

	if tag == HK_STR_INDEX_OF {
		sv := self.lower_expr(hir, hir.lhs(node))
		nv := self.lower_expr(hir, hir.rhs(node))
		return self.func.emit(self.cur, MOP_STR_INDEX_OF, ty, sv, nv, span)
	}

	if tag == HK_LIST_SORT_CMP {
		pv := self.lower_expr(hir, hir.lhs(node))
		cv := self.lower_expr(hir, hir.rhs(node))
		return self.func.emit(self.cur, MOP_LIST_SORT_CMP, TY_VOID, pv, cv, span)
	}

	if tag == HK_LIST_REMOVE {
		pv := self.lower_expr(hir, hir.lhs(node))
		iv := self.lower_expr(hir, hir.rhs(node))
		lty := hir.ty(hir.lhs(node))
		ety := if lty >= MIR_TY_LIST_BASE and lty < MIR_TY_MAP_BASE {
			hir.list_elems[(lty - MIR_TY_LIST_BASE).to_int()]
		} else {
			TY_VOID
		}

		if ety != TY_VOID and type_has_close(hir, self.shared.close_fns, ety, 0) {
			old := self.func.emit(self.cur, MOP_LIST_REMOVE, ety, pv, iv, span.clone())
			_ac := self.after_call(hir, node, old, span.clone())
			old_loc := self.func.add_local(ety)
			_os := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				old_loc,
				old,
				span.clone(),
			)
			self.emit_close_temp(hir, ety, old_loc, span, 0)
			return MIR_NONE
		}

		res := self.func.emit(self.cur, MOP_LIST_REMOVE, TY_VOID, pv, iv, span.clone())
		return self.after_call(hir, node, res, span)
	}

	if tag == HK_LIST_SPLICE {
		pv := self.lower_expr(hir, hir.lhs(node))
		ex := hir.rhs(node).to_int()
		sv := self.lower_expr(hir, hir.extra[ex])
		cv := self.lower_expr(hir, hir.extra[ex + 1])
		rv := self.lower_expr(hir, hir.extra[ex + 2])
		mex := self.func.push_extra(sv)
		_c := self.func.push_extra(cv)
		_r := self.func.push_extra(rv)
		lty := hir.ty(hir.lhs(node))
		ety := if lty >= MIR_TY_LIST_BASE and lty < MIR_TY_MAP_BASE {
			hir.list_elems[(lty - MIR_TY_LIST_BASE).to_int()]
		} else {
			TY_VOID
		}

		if ety != TY_VOID and type_has_close(hir, self.shared.close_fns, ety, 0) {
			taken := self.func.emit(
				self.cur,
				MOP_LIST_SPLICE,
				lty,
				pv,
				mex,
				span.clone(),
			)
			_ac := self.after_call(hir, node, taken, span.clone())
			tk_loc := self.func.add_local(lty)
			_st := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				tk_loc,
				taken,
				span.clone(),
			)
			self.emit_close_list_temp(hir, lty, tk_loc, span, 0)
			return MIR_NONE
		}

		res := self.func.emit(self.cur, MOP_LIST_SPLICE, TY_VOID, pv, mex, span.clone())
		return self.after_call(hir, node, res, span)
	}

	if tag == HK_LIST_SET {
		self.emit_list_set_node(hir, node, span)
		return MIR_NONE
	}

	if tag == HK_LIST_INSERT {
		pv := self.lower_expr(hir, hir.lhs(node))
		ex := hir.rhs(node).to_int()
		iv := self.lower_expr(hir, hir.extra[ex])
		vv := self.lower_expr(hir, hir.extra[ex + 1])
		lty := hir.ty(hir.lhs(node))
		ety := if lty >= MIR_TY_LIST_BASE and lty < MIR_TY_MAP_BASE {
			hir.list_elems[(lty - MIR_TY_LIST_BASE).to_int()]
		} else {
			TY_VOID
		}
		has_close := (
			ety != TY_VOID
			and type_has_close(hir, self.shared.close_fns, ety, 0)
		)
		needs_drop := (
			self.drops_enabled
			and (
				ety == MIR_TY_STRING
				or mir_is_bytes(ety)
				or ety >= MIR_TY_STRUCT_BASE
			)
		)
		incoming_mark := self.pend_local.length()

		if has_close or needs_drop {
			v_loc := self.func.add_local(ety)
			_vs := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				v_loc,
				vv,
				span.clone(),
			)
			self.pend_local.append(v_loc)
			self.pend_ty.append(ety)
			self.pend_flag.append(MIR_NONE)
		}

		mex := self.func.push_extra(iv)
		_v := self.func.push_extra(vv)
		res := self.func.emit(self.cur, MOP_LIST_INSERT, TY_VOID, pv, mex, span.clone())
		_ac := self.after_call(hir, node, res, span)
		self.forget_temps(incoming_mark)
		return res
	}

	if tag == HK_LIST_REPEAT {
		lv := self.lower_expr(hir, hir.lhs(node))
		cv := self.lower_expr(hir, hir.rhs(node))
		return self.func.emit(self.cur, MOP_LIST_REPEAT, ty, lv, cv, span)
	}

	if tag == HK_IFACE_BOX {
		vv := self.lower_expr(hir, hir.lhs(node))
		box := self.func.emit(
			self.cur,
			MOP_IFACE_BOX,
			ty,
			vv,
			hir.rhs(node),
			span.clone(),
		)
		if not self.owned_boxes.contains(node) {
			return self.func.emit(self.cur, MOP_IFACE_BORROW, ty, box, 0, span)
		}

		return box
	}

	if tag == HK_IFACE_CALL {
		iv := self.lower_expr(hir, hir.lhs(node))
		ex := hir.rhs(node).to_int()
		midx := hir.extra[ex]
		fid := hir.extra[ex + 1]
		argc := hir.extra[ex + 2].to_int()
		arg_vals := (0..argc).map(i => self.lower_expr(hir, hir.extra[ex + 3 + i]))
		mex := self.func.push_extra(midx)
		_f := self.func.push_extra(fid)
		_c := self.func.push_extra(argc.to_uint32() or 0)
		for av in arg_vals {
			_p := self.func.push_extra(av)
		}

		made := self.func.emit(self.cur, MOP_IFACE_CALL, ty, iv, mex, span.clone())
		return self.after_call(hir, node, made, span)
	}

	if tag == HK_OK_OR {
		ov := self.lower_expr(hir, hir.lhs(node))
		ev := self.lower_expr(hir, hir.rhs(node))
		is_s := self.func.emit(self.cur, MOP_IS_NOT_NULL, TY_BOOL, ov, 0, span.clone())
		res_loc := self.func.add_local(ty)
		hit_blk := self.func.new_block()
		miss_blk := self.func.new_block()
		done_blk := self.func.new_block()
		bex := self.func.push_extra(hit_blk)
		_b2 := self.func.push_extra(miss_blk)
		self.func.terminate(self.cur, MOP_BRIF, is_s, bex, span.clone())
		self.cur = hit_blk

		var ok_ty = TY_VOID
		var err_ty = hir.ty(hir.rhs(node))

		if mir_is_result(ty) {
			idx := (ty - MIR_TY_RESULT_BASE).to_int()
			if idx < hir.result_oks.length() { ok_ty = hir.result_oks[idx] }
			if idx < hir.result_errs.length() { err_ty = hir.result_errs[idx] }
		}

		has_close := type_has_close(hir, self.shared.close_fns, err_ty, 0)
		needs_drop := (
			self.drops_enabled
			and (
				err_ty == MIR_TY_STRING
				or mir_is_bytes(err_ty)
				or err_ty >= MIR_TY_STRUCT_BASE
			)
		)

		if has_close or needs_drop {
			eloc := self.func.add_local(err_ty)
			_se := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				eloc,
				ev,
				span.clone(),
			)

			if has_close {
				self.emit_close_temp(hir, err_ty, eloc, span.clone(), 0)
			} else {
				_de := self.func.emit(
					self.cur,
					MOP_DROP,
					err_ty,
					eloc,
					MIR_NONE,
					span.clone(),
				)
			}
		}

		uv := self.func.emit(self.cur, MOP_NULLABLE_UNWRAP, ok_ty, ov, 0, span.clone())
		rv := self.func.emit(self.cur, MOP_RES_OK, ty, uv, 0, span.clone())
		_s0 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			res_loc,
			rv,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span.clone())
		self.cur = miss_blk

		er := self.func.emit(self.cur, MOP_RES_ERR, ty, ev, 0, span.clone())
		_s1 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			res_loc,
			er,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span.clone())
		self.cur = done_blk
		return self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, res_loc, 0, span)
	}

	if (
		tag == HK_BYTES_INDEX_OF_BYTE
		or tag == HK_BYTES_VIEW
		or tag == HK_STR_SCALAR_AT
	) {
		av := self.lower_expr(hir, hir.lhs(node))
		ex := hir.rhs(node).to_int()
		p0 := self.lower_expr(hir, hir.extra[ex])
		def_h := hir.extra[ex + 1]
		var p1 = p0
		if def_h != HIR_NONE {
			p1 = self.lower_expr(hir, def_h)
		}

		mex := self.func.push_extra(p0)
		_e := self.func.push_extra(p1)

		// A text's scalar offset carries whether a default was written, as a third
		// value.
		if tag == HK_STR_SCALAR_AT {
			if def_h != HIR_NONE and is_nullable_ty(hir.ty(def_h)) {
				is_s := self.func.emit(
					self.cur,
					MOP_IS_NOT_NULL,
					TY_BOOL,
					p1,
					0,
					span.clone(),
				)
				def_loc := self.func.add_local(TY_INT)
				has_loc := self.func.add_local(TY_INT)
				some_blk := self.func.new_block()
				none_blk := self.func.new_block()
				join_blk := self.func.new_block()
				bex := self.func.push_extra(some_blk)
				_b2 := self.func.push_extra(none_blk)
				self.func.terminate(self.cur, MOP_BRIF, is_s, bex, span.clone())
				self.cur = some_blk

				unw := self.func.emit(
					self.cur,
					MOP_NULLABLE_UNWRAP,
					TY_INT,
					p1,
					0,
					span.clone(),
				)
				_sd := self.func.emit(
					self.cur,
					MOP_LOCAL_STORE,
					TY_VOID,
					def_loc,
					unw,
					span.clone(),
				)
				one_idx := self.func.add_int(1)
				one_v := self.func.emit(
					self.cur,
					MOP_ICONST,
					TY_INT,
					one_idx,
					0,
					span.clone(),
				)
				_sh := self.func.emit(
					self.cur,
					MOP_LOCAL_STORE,
					TY_VOID,
					has_loc,
					one_v,
					span.clone(),
				)
				self.func.terminate(self.cur, MOP_JMP, join_blk, 0, span.clone())
				self.cur = none_blk

				zero_idx := self.func.add_int(0)
				zero_v := self.func.emit(
					self.cur,
					MOP_ICONST,
					TY_INT,
					zero_idx,
					0,
					span.clone(),
				)
				_zd := self.func.emit(
					self.cur,
					MOP_LOCAL_STORE,
					TY_VOID,
					def_loc,
					zero_v,
					span.clone(),
				)
				_zh := self.func.emit(
					self.cur,
					MOP_LOCAL_STORE,
					TY_VOID,
					has_loc,
					zero_v,
					span.clone(),
				)
				self.func.terminate(self.cur, MOP_JMP, join_blk, 0, span.clone())
				self.cur = join_blk

				dv := self.func.emit(
					self.cur,
					MOP_LOCAL_LOAD,
					TY_INT,
					def_loc,
					0,
					span.clone(),
				)
				hv := self.func.emit(
					self.cur,
					MOP_LOCAL_LOAD,
					TY_INT,
					has_loc,
					0,
					span.clone(),
				)
				sex := self.func.push_extra(p0)
				_sd2 := self.func.push_extra(dv)
				_sh2 := self.func.push_extra(hv)
				res := self.func.emit(
					self.cur,
					MOP_STR_SCALAR_AT,
					ty,
					av,
					sex,
					span.clone(),
				)
				return self.keep_copy(node, res, span)
			}

			has_idx := self.func.add_int(if def_h == HIR_NONE { 0 } else { 1 })
			hv := self.func.emit(self.cur, MOP_ICONST, TY_INT, has_idx, 0, span.clone())
			_h := self.func.push_extra(hv)
		}

		op := if tag == HK_BYTES_INDEX_OF_BYTE {
			MOP_BYTES_INDEX_OF_BYTE
		} else if tag == HK_BYTES_VIEW {
			MOP_BYTES_VIEW
		} else {
			MOP_STR_SCALAR_AT
		}
		res := self.func.emit(self.cur, op, ty, av, mex, span.clone())
		return self.keep_copy(node, res, span)
	}

	if tag == HK_LIST_GET_OPT {
		lv := self.lower_expr(hir, hir.lhs(node))
		iv := self.lower_expr(hir, hir.rhs(node))
		ln := self.func.emit(self.cur, MOP_LIST_LEN, TY_INT, lv, 0, span.clone())
		z_idx := self.func.add_int(0)
		z := self.func.emit(self.cur, MOP_ICONST, TY_INT, z_idx, 0, span.clone())
		idx_loc := self.func.add_local(TY_INT)
		is_neg := self.func.emit(self.cur, MOP_CMP_LT, TY_BOOL, iv, z, span.clone())
		neg_blk := self.func.new_block()
		pos_blk := self.func.new_block()
		chk_blk := self.func.new_block()
		nex := self.func.push_extra(neg_blk)
		_n2 := self.func.push_extra(pos_blk)
		self.func.terminate(self.cur, MOP_BRIF, is_neg, nex, span.clone())
		self.cur = neg_blk

		adj := self.func.emit(self.cur, MOP_ADD_CHK, TY_INT, iv, ln, span.clone())
		_sn := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			idx_loc,
			adj,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, chk_blk, 0, span.clone())
		self.cur = pos_blk

		_sp := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			idx_loc,
			iv,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, chk_blk, 0, span.clone())
		self.cur = chk_blk

		pos := self.func.emit(
			self.cur,
			MOP_LOCAL_LOAD,
			TY_INT,
			idx_loc,
			0,
			span.clone(),
		)
		ge0 := self.func.emit(self.cur, MOP_CMP_GE, TY_BOOL, pos, z, span.clone())
		lt := self.func.emit(self.cur, MOP_CMP_LT, TY_BOOL, pos, ln, span.clone())
		ok := self.func.emit(self.cur, MOP_AND, TY_BOOL, ge0, lt, span.clone())
		res_loc := self.func.add_local(ty)
		hit_blk := self.func.new_block()
		miss_blk := self.func.new_block()
		done_blk := self.func.new_block()
		bex := self.func.push_extra(hit_blk)
		_b2 := self.func.push_extra(miss_blk)
		self.func.terminate(self.cur, MOP_BRIF, ok, bex, span.clone())
		self.cur = hit_blk

		ety := ty - MIR_TY_NULLABLE_BASE
		ev := self.func.emit(self.cur, MOP_LIST_GET, ety, lv, pos, span.clone())
		ev_out := self.keep_copy(node, ev, span.clone())
		wv := self.func.emit(self.cur, MOP_NULLABLE_WRAP, ty, ev_out, 0, span.clone())
		_sh := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			res_loc,
			wv,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span.clone())
		self.cur = miss_blk

		nv := self.func.emit(self.cur, MOP_NULL, ty, 0, 0, span.clone())
		_sm := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			res_loc,
			nv,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, done_blk, 0, span.clone())
		self.cur = done_blk
		return self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, res_loc, 0, span)
	}

	if tag == HK_MAP_ENTRIES {
		map_h := hir.lhs(node)
		mty := hir.ty(map_h)
		mi := (mty - 17500).to_int()
		kt := hir.map_keys[mi]
		vt := hir.map_vals[mi]
		entry_sid := hir.rhs(node)
		var st_base UInt32 = 100
		entry_ty := st_base + entry_sid
		mv := self.lower_expr(hir, map_h)
		ks_v := self.func.emit(self.cur, MOP_MAP_KEYS, ty, mv, 0, span.clone())
		vs_v := self.func.emit(self.cur, MOP_MAP_VALUES, ty, mv, 0, span.clone())
		ks_loc := self.func.add_local(ty)
		vs_loc := self.func.add_local(ty)
		_sk := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			ks_loc,
			ks_v,
			span.clone(),
		)
		_sv := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			vs_loc,
			vs_v,
			span.clone(),
		)
		ln_v := self.func.emit(self.cur, MOP_LIST_LEN, TY_INT, ks_v, 0, span.clone())
		ln_loc := self.func.add_local(TY_INT)
		_sn := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			ln_loc,
			ln_v,
			span.clone(),
		)
		out_loc := self.func.add_local(ty)
		em_v := self.func.emit(self.cur, MOP_LIST_NEW, ty, 0, 0, span.clone())
		_so := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			out_loc,
			em_v,
			span.clone(),
		)
		idx_loc := self.func.add_local(TY_INT)
		z_idx := self.func.add_int(0)
		zv := self.func.emit(self.cur, MOP_ICONST, TY_INT, z_idx, 0, span.clone())
		_si := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			idx_loc,
			zv,
			span.clone(),
		)
		head := self.func.new_block()
		body := self.func.new_block()
		exit := self.func.new_block()
		self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
		self.cur = head

		ci := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, span.clone())
		cl := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, ln_loc, 0, span.clone())
		cond := self.func.emit(self.cur, MOP_CMP_LT, TY_BOOL, ci, cl, span.clone())
		bex := self.func.push_extra(body)
		_b2 := self.func.push_extra(exit)
		self.func.terminate(self.cur, MOP_BRIF, cond, bex, span.clone())
		self.cur = body

		k_list := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, ks_loc, 0, span.clone())
		v_list := self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, vs_loc, 0, span.clone())
		iv := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, span.clone())
		kv := self.func.emit(self.cur, MOP_LIST_GET, kt, k_list, iv, span.clone())
		vv := self.func.emit(self.cur, MOP_LIST_GET, vt, v_list, iv, span.clone())
		sex := self.func.push_extra(2)
		_p0 := self.func.push_extra(kv)
		_p1 := self.func.push_extra(vv)
		ent := self.func.emit(
			self.cur,
			MOP_STRUCT_INIT,
			entry_ty,
			entry_sid,
			sex,
			span.clone(),
		)
		optr := self.func.emit(self.cur, MOP_LOCAL_ADDR, ty, out_loc, 0, span.clone())
		_ap := self.func.emit(
			self.cur,
			MOP_LIST_APPEND,
			TY_VOID,
			optr,
			ent,
			span.clone(),
		)
		o_idx := self.func.add_int(1)
		one := self.func.emit(self.cur, MOP_ICONST, TY_INT, o_idx, 0, span.clone())
		nxt := self.func.emit(self.cur, MOP_ADD_CHK, TY_INT, iv, one, span.clone())
		_sn2 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			idx_loc,
			nxt,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
		self.cur = exit

		if self.drops_enabled and self.int_list_ty != 0 {
			_dk := self.func.emit(
				self.cur,
				MOP_DROP,
				self.int_list_ty,
				ks_loc,
				MIR_NONE,
				span.clone(),
			)
			_dv := self.func.emit(
				self.cur,
				MOP_DROP,
				self.int_list_ty,
				vs_loc,
				MIR_NONE,
				span.clone(),
			)
		}

		return self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, out_loc, 0, span)
	}

	if tag == HK_STR_FIND_CHAR {
		item_loc := hir.lhs(node)
		ex := hir.rhs(node).to_int()
		sv := self.lower_expr(hir, hir.extra[ex])
		pred_h := hir.extra[ex + 1]
		s_loc := self.func.add_local(TY_STRING)
		_ss := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			s_loc,
			sv,
			span.clone(),
		)
		ln_v := self.func.emit(self.cur, MOP_STR_LEN, TY_INT, sv, 0, span.clone())
		ln_loc := self.func.add_local(TY_INT)
		_sn := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			ln_loc,
			ln_v,
			span.clone(),
		)
		idx_loc := self.func.add_local(TY_INT)
		z_idx := self.func.add_int(0)
		zv := self.func.emit(self.cur, MOP_ICONST, TY_INT, z_idx, 0, span.clone())
		_si := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			idx_loc,
			zv,
			span.clone(),
		)
		res_loc := self.func.add_local(ty)
		nv := self.func.emit(self.cur, MOP_NULL, ty, 0, 0, span.clone())
		_sr := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			res_loc,
			nv,
			span.clone(),
		)
		head := self.func.new_block()
		body := self.func.new_block()
		hit := self.func.new_block()
		step := self.func.new_block()
		exit := self.func.new_block()
		self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
		self.cur = head

		ci := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, span.clone())
		cl := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, ln_loc, 0, span.clone())
		cond := self.func.emit(self.cur, MOP_CMP_LT, TY_BOOL, ci, cl, span.clone())
		bex := self.func.push_extra(body)
		_b2 := self.func.push_extra(exit)
		self.func.terminate(self.cur, MOP_BRIF, cond, bex, span.clone())
		self.cur = body

		cur_s := self.func.emit(
			self.cur,
			MOP_LOCAL_LOAD,
			TY_STRING,
			s_loc,
			0,
			span.clone(),
		)
		cur_i := self.func.emit(
			self.cur,
			MOP_LOCAL_LOAD,
			TY_INT,
			idx_loc,
			0,
			span.clone(),
		)
		o_idx := self.func.add_int(1)
		one := self.func.emit(self.cur, MOP_ICONST, TY_INT, o_idx, 0, span.clone())
		nxt := self.func.emit(self.cur, MOP_ADD_CHK, TY_INT, cur_i, one, span.clone())
		slex := self.func.push_extra(cur_i)
		_sle := self.func.push_extra(nxt)
		ch := self.func.emit(
			self.cur,
			MOP_STR_SLICE,
			TY_STRING,
			cur_s,
			slex,
			span.clone(),
		)
		_sc := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			item_loc,
			ch,
			span.clone(),
		)
		pv := self.lower_branch_val(hir, pred_h)
		pex := self.func.push_extra(hit)
		_p2 := self.func.push_extra(step)
		self.func.terminate(self.cur, MOP_BRIF, pv, pex, span.clone())
		self.cur = hit

		hi := self.func.emit(self.cur, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, span.clone())
		hw := self.func.emit(self.cur, MOP_NULLABLE_WRAP, ty, hi, 0, span.clone())
		_sh := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			res_loc,
			hw,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, exit, 0, span.clone())
		self.cur = step

		_sn2 := self.func.emit(
			self.cur,
			MOP_LOCAL_STORE,
			TY_VOID,
			idx_loc,
			nxt,
			span.clone(),
		)
		self.func.terminate(self.cur, MOP_JMP, head, 0, span.clone())
		self.cur = exit
		return self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, res_loc, 0, span)
	}

	if tag == HK_STR_LIT {
		text := hir.strings.get(hir.lhs(node)).clone()
		idx := self.func.add_string(text)
		return self.func.emit(self.cur, MOP_SCONST, ty, idx, 0, span)
	}

	if tag == HK_FLOAT_LIT {
		text := hir.strings.get(hir.lhs(node)).clone()
		idx := self.func.add_string(text)
		return self.func.emit(self.cur, MOP_FCONST, ty, idx, 0, span)
	}

	if tag == HK_CLOSURE {
		env_h := hir.rhs(node)
		env_v := if env_h != HIR_NONE {
			self.lower_expr(hir, env_h)
		} else {
			MIR_NONE
		}
		clo := self.func.emit(
			self.cur,
			MOP_CLOSURE,
			ty,
			hir.lhs(node),
			env_v,
			span.clone(),
		)
		if (
			env_h != HIR_NONE
			and hir.tag(env_h) != HK_LOCAL_ADDR
			and not self.owned_closures.contains(node)
		) {
			return self.func.emit(self.cur, MOP_CLOSURE_BORROW, ty, clo, 0, span)
		}

		return clo
	}

	if tag == HK_FN_VALUE {
		adapter := self.shared.adapters.get(hir.lhs(node)) or 0
		return self.func.emit(self.cur, MOP_CLOSURE, ty, adapter, MIR_NONE, span)
	}

	if tag == HK_INDIRECT_CALL and hir_c_fn_sig(hir, hir.ty(hir.lhs(node))) != 0 {
		// A call through a `CFn[F]`: C's convention, to the address the pointer holds.
		sig_fn := (
			self.shared.c_calls.get(
				hir_c_fn_sig(hir, hir.ty(hir.lhs(node)))
			)
			or MIR_NONE
		)
		callee_v := self.lower_expr(hir, hir.lhs(node))
		address := self.c_address(callee_v, span.clone())
		ex := hir.rhs(node).to_int()
		argc := hir.extra[ex].to_int()
		cwb_mark := self.c_wb_dest.length()
		argv := (0..argc).map(k => self.lower_expr(hir, hir.extra[ex + 1 + k]))
		mex := self.func.push_extra((argc + 1).to_uint32() or 0)
		_a := self.func.push_extra(address)
		for av in argv { _p := self.func.push_extra(av) }

		made := self.func.emit(self.cur, MOP_CALL, ty, sig_fn, mex, span.clone())

		// What C wrote through a `pointer_to` argument goes back into its place.
		self.finish_c_writebacks(cwb_mark, span)
		return made
	}

	if tag == HK_INDIRECT_CALL {
		callee_v := self.lower_expr(hir, hir.lhs(node))
		ex := hir.rhs(node).to_int()
		argc := hir.extra[ex].to_int()
		argv := (0..argc).map(k => self.lower_expr(hir, hir.extra[ex + 1 + k]))
		mex := self.func.push_extra(argc.to_uint32() or 0)
		for av in argv { _p := self.func.push_extra(av) }

		made := self.func.emit(
			self.cur,
			MOP_INDIRECT_CALL,
			ty,
			callee_v,
			mex,
			span.clone(),
		)
		return self.after_call(hir, node, made, span)
	}

	if tag == HK_PRINT {
		arg_node := hir.lhs(node)
		arg_val := self.lower_expr(hir, arg_node)
		end_node := hir.rhs(node)
		end_val := if end_node != 0 {
			self.lower_expr(hir, end_node)
		} else {
			0
		}
		op := if hir.ty(
			arg_node
		) == TY_STRING { MOP_PRINT_STR } else { MOP_PRINT_INT }
		return self.func.emit(self.cur, op, TY_VOID, arg_val, end_val, span)
	}

	if tag == HK_STRUCT_INIT {
		sid := hir.lhs(node)
		ex := hir.rhs(node).to_int()
		fc := hir.extra[ex].to_int()
		st := hir.structs[sid.to_int()]

		if st.is_c_union {
			slot := self.c_zeroed_slot(hir, ty, span.clone())

			for ui in 0..fc {
				fnode := hir.extra[ex + 1 + ui]

				if fnode != HIR_NONE {
					fv := self.lower_expr(hir, fnode)
					_st := self.func.emit(
						self.cur,
						MOP_C_STORE,
						TY_VOID,
						slot,
						fv,
						span.clone(),
					)
					break
				}
			}

			return self.func.emit(self.cur, MOP_C_LOAD, ty, slot, 0, span)
		}

		var vals = List[UInt32]()
		var field_flags = List[UInt32]()
		var fi = 0

		while fi < fc {
			fnode := hir.extra[ex + 1 + fi]
			fv := self.lower_expr(hir, fnode)
			vals.append(fv)

			if (
				self.drops_enabled
				and not self.func.is_terminated(self.cur)
				and fv != MIR_NONE
				and fi + 1 < fc
				and not (
					fi < st.field_borrows.length()
					and st.field_borrows[fi]
				)
				and not (
					fi < st.field_is_ptr.length()
					and st.field_is_ptr[fi]
				)
			) {
				fty := hir.ty(fnode)

				if type_has_close(hir, self.shared.close_fns, fty, 0) {
					tloc := self.func.add_local(fty)
					tflag := self.func.add_local(TY_BOOL)
					self.deferred_init_flags.append(tflag)

					_st := self.func.emit(
						self.cur,
						MOP_LOCAL_STORE,
						TY_VOID,
						tloc,
						fv,
						span.clone(),
					)
					tv := self.func.emit(
						self.cur,
						MOP_BCONST,
						TY_BOOL,
						1,
						0,
						span.clone(),
					)
					_sf := self.func.emit(
						self.cur,
						MOP_LOCAL_STORE,
						TY_VOID,
						tflag,
						tv,
						span.clone(),
					)
					self.pend_local.append(tloc)
					self.pend_ty.append(fty)
					self.pend_flag.append(tflag)
					field_flags.append(tflag)
				}
			}

			fi += 1
		}

		for ff in field_flags {
			fv0 := self.func.emit(self.cur, MOP_BCONST, TY_BOOL, 0, 0, span.clone())
			_cf := self.func.emit(
				self.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				ff,
				fv0,
				span.clone(),
			)
		}

		mex := self.func.push_extra(vals.length().to_uint32() or 0)
		for v in vals { _p := self.func.push_extra(v) }
		return self.func.emit(self.cur, MOP_STRUCT_INIT, ty, sid, mex, span)
	}

	if tag == HK_FIELD_GET {
		lhs := hir.lhs(node)
		before := self.pend_local.length()
		target := self.lower_expr(hir, lhs)
		lhs_ty := hir.ty(lhs)

		if is_struct_ty(lhs_ty) and hir.structs[struct_idx(lhs_ty)].is_c_union {
			slot := self.c_zeroed_slot(hir, lhs_ty, span.clone())
			_st := self.func.emit(
				self.cur,
				MOP_C_STORE,
				TY_VOID,
				slot,
				target,
				span.clone(),
			)

			if ty == TY_BOOL {
				byte := self.func.emit(
					self.cur,
					MOP_C_LOAD,
					TY_UINT8,
					slot,
					0,
					span.clone(),
				)
				at := self.func.add_int(0)
				zero := self.func.emit(
					self.cur,
					MOP_ICONST,
					TY_UINT8,
					at,
					0,
					span.clone(),
				)
				return self.func.emit(self.cur, MOP_CMP_NE, TY_BOOL, byte, zero, span)
			}

			return self.func.emit(self.cur, MOP_C_LOAD, ty, slot, 0, span)
		}

		if self.temp_field_moves.contains(node) {
			if hir.close_temps.contains(lhs) and self.pend_local.length() > before {
				self.forget_temps(self.pend_local.length() - 1)
			}

			v := self.func.emit(
				self.cur,
				MOP_FIELD_GET,
				ty,
				target,
				hir.rhs(node),
				span.clone(),
			)
			self.drop_struct_temp_except(
				hir,
				hir.ty(lhs),
				target,
				hir.rhs(node).to_int(),
				span.clone(),
			)
			self.clear_move_flag(hir, node, span)
			return v
		}

		v := self.func.emit(
			self.cur,
			MOP_FIELD_GET,
			ty,
			target,
			hir.rhs(node),
			span.clone(),
		)
		self.clear_move_flag(hir, node, span)
		return v
	}

	if tag == HK_CALL {
		callee := hir.lhs(node)
		ex := hir.rhs(node).to_int()
		argc := hir.extra[ex].to_int()
		cwb_mark := self.c_wb_dest.length()

		// `c_fn(f)` is the address of `f`'s entry: the function value is never made.
		if hir.funcs[callee.to_int()].c_op == C_OP_CFN {
			entry := self.shared.c_entries.get(hir.lhs(hir.extra[ex + 1])) or MIR_NONE
			addr := self.func.emit(
				self.cur,
				MOP_CLOSURE,
				TY_INT,
				entry,
				MIR_NONE,
				span.clone(),
			)
			return self.c_pointer(ty, addr, span)
		}

		var vals = List[UInt32]()
		var vi = 0

		while vi < argc {
			vals.append(self.lower_expr(hir, hir.extra[ex + 1 + vi]))
			vi += 1
		}

		mex := self.func.push_extra(vals.length().to_uint32() or 0)
		for v in vals {
			_p := self.func.push_extra(v)
		}

		raw_ty := hir.funcs[callee.to_int()].raw_ret_type
		cop := hir.funcs[callee.to_int()].c_op
		if cop != C_OP_NONE {
			return self.lower_c_op(
				hir,
				cop,
				hir.funcs[callee.to_int()].c_type_arg,
				hir.funcs[callee.to_int()].param_types,
				vals,
				ty,
				span,
			)
		}

		if raw_ty == 0 and self.shared.scalar_fns.contains(callee) {
			sop := self.shared.scalar_fns[callee]
			if self.scalar_call_fits(sop, vals, ty) {
				return self.func.emit(
					self.cur,
					sop,
					ty,
					vals[0],
					if vals.length() > 1 { vals[1] } else { 0 },
					span,
				)
			}
		}

		if raw_ty == 0 {
			errno_inner := if hir.funcs[callee.to_int()].is_extern and hir.funcs[
				callee.to_int()
			].is_c_abi {
				hir_c_errno_inner(hir, ty)
			} else {
				0
			}
			var made UInt32 = 0

			if errno_inner != 0 {
				raw_v := self.func.emit(
					self.cur,
					MOP_CALL,
					errno_inner,
					callee,
					mex,
					span.clone(),
				)
				is_last := hir_is_c_last_error(hir, ty)
				err_fn := if is_last { self.shared.c_last_error_fn } else { self.shared.c_errno_fn }
				err_ty := if is_last { TY_UINT32 } else { TY_INT32 }
				eex := self.func.push_extra(0)
				err_v := self.func.emit(
					self.cur,
					MOP_CALL,
					err_ty,
					err_fn,
					eex,
					span.clone(),
				)
				sex := self.func.push_extra(2)
				_p1 := self.func.push_extra(raw_v)
				_p2 := self.func.push_extra(err_v)
				made = self.func.emit(
					self.cur,
					MOP_STRUCT_INIT,
					ty,
					(ty - MIR_TY_STRUCT_BASE),
					sex,
					span.clone(),
				)
			} else {
				made = self.func.emit(self.cur, MOP_CALL, ty, callee, mex, span.clone())
			}

			self.finish_c_writebacks(cwb_mark, span.clone())

			res := self.after_call(hir, node, made, span.clone())
			return self.keep_copy(node, res, span)
		}

		made := self.lower_status_call(hir, callee, mex, raw_ty, ty, span.clone())
		self.finish_c_writebacks(cwb_mark, span.clone())

		res := self.after_call(hir, node, made, span.clone())
		return self.keep_copy(node, res, span)
	}

	if tag == HK_IF {
		cond_mark := self.pend_local.length()
		cond := self.lower_expr(hir, hir.lhs(node))

		if ty == TY_VOID {
			self.drop_temps(hir, cond_mark, span.clone())

			// The sites keyed to a `?` are the scope ends of its error path, emitted
			// there; the condition's value continuing must not drop them too.
			if hir.tag(hir.lhs(node)) != HK_TRY {
				self.emit_drops_for(
					hir,
					hir.lhs(node),
					false,
					span.clone(),
					run_closes: true,
				)
			}
		}

		ex := hir.rhs(node).to_int()
		then_node := hir.extra[ex]
		else_node := hir.extra[ex + 1]
		then_blk := self.func.new_block()
		else_blk := self.func.new_block()
		join_blk := self.func.new_block()
		has_val := ty != TY_VOID
		tmp := if has_val {
			self.func.add_local(ty)
		} else {
			0
		}
		bex := self.func.push_extra(then_blk)
		_e := self.func.push_extra(else_blk)
		self.func.terminate(self.cur, MOP_BRIF, cond, bex, span.clone())
		self.cur = then_blk

		var then_temp = false
		var else_temp = false

		if has_val {
			tr := self.lower_branch_val_info(hir, then_node)
			var tv = tr.val
			then_temp = tr.is_temp

			if not self.func.is_terminated(self.cur) and tv != MIR_NONE {
				tv_ty := self.func.tys[tv.to_int()]

				if tv_ty != ty {
					if ty >= MIR_TY_NULLABLE_BASE and tv_ty == ty - MIR_TY_NULLABLE_BASE {
						tv = self.func.emit(
							self.cur,
							MOP_NULLABLE_WRAP,
							ty,
							tv,
							0,
							span.clone(),
						)
					} else if ty >= MIR_TY_NULLABLE_BASE and tv_ty == 16 {
						tv = self.func.emit(self.cur, MOP_NULL, ty, 0, 0, span.clone())
					} else {
						tv = self.func.emit(self.cur, MOP_CAST, ty, tv, 0, span.clone())
					}
				}

				tv = self.own_iface_val(hir, then_node, tv, ty, span.clone())

				_st := self.func.emit(
					self.cur,
					MOP_LOCAL_STORE,
					TY_VOID,
					tmp,
					tv,
					span.clone(),
				)
			}
		} else {
			self.lower_stmt(hir, then_node)
		}

		if not self.func.is_terminated(self.cur) {
			self.func.terminate(self.cur, MOP_JMP, join_blk, 0, span.clone())
		}
		self.cur = else_blk

		if else_node != HIR_NONE {
			if has_val {
				er := self.lower_branch_val_info(hir, else_node)
				var ev = er.val
				else_temp = er.is_temp

				if not self.func.is_terminated(self.cur) and ev != MIR_NONE {
					ev_ty := self.func.tys[ev.to_int()]

					if ev_ty != ty {
						if (
							ty >= MIR_TY_NULLABLE_BASE
							and ev_ty == ty - MIR_TY_NULLABLE_BASE
						) {
							ev = self.func.emit(
								self.cur,
								MOP_NULLABLE_WRAP,
								ty,
								ev,
								0,
								span.clone(),
							)
						} else if ty >= MIR_TY_NULLABLE_BASE and ev_ty == 16 {
							ev = self.func.emit(
								self.cur,
								MOP_NULL,
								ty,
								0,
								0,
								span.clone(),
							)
						} else {
							ev = self.func.emit(
								self.cur,
								MOP_CAST,
								ty,
								ev,
								0,
								span.clone(),
							)
						}
					}

					ev = self.own_iface_val(hir, else_node, ev, ty, span.clone())

					_se := self.func.emit(
						self.cur,
						MOP_LOCAL_STORE,
						TY_VOID,
						tmp,
						ev,
						span.clone(),
					)
				}
			} else if hir.tag(else_node) == HK_IF {
				_v := self.lower_expr(hir, else_node)
			} else {
				self.lower_stmt(hir, else_node)
			}
		}

		if not self.func.is_terminated(self.cur) {
			self.func.terminate(self.cur, MOP_JMP, join_blk, 0, span.clone())
		}
		self.cur = join_blk

		if has_val {
			if self.drops_enabled and (then_temp or else_temp) {
				then_tail := branch_tail_node(hir, then_node)
				else_tail := if else_node != HIR_NONE {
					branch_tail_node(hir, else_node)
				} else {
					HIR_NONE
				}
				then_ok := (
					then_temp
					or (
						then_tail != HIR_NONE
						and hir.tag(then_tail) == HK_NULL
					)
				)
				else_ok := (
					else_temp
					or (
						else_tail != HIR_NONE
						and hir.tag(else_tail) == HK_NULL
					)
				)

				if then_ok and else_ok {
					self.pend_local.append(tmp)
					self.pend_ty.append(ty)
					self.pend_flag.append(MIR_NONE)
				}
			}

			return self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, tmp, 0, span)
		}

		return MIR_NONE
	}

	// Binary ops (unroll left spine iteratively to avoid stack overflow on long chains)
	var spine = List[UInt32]()
	var cur = node

	while (cur != HIR_NONE and is_plain_bin_tag(hir.tag(cur))) {
		spine.append(cur)
		cur = hir.lhs(cur)
	}

	if spine.is_empty() {
		lhs := self.lower_expr(hir, hir.lhs(node))
		rhs := self.lower_expr(hir, hir.rhs(node))
		return self.func.emit(self.cur, map_bin_op(tag), ty, lhs, rhs, span)
	}

	var acc = self.lower_expr(hir, cur)
	var si = spine.length() - 1

	while si >= 0 {
		n := spine[si]
		rv := self.lower_expr(hir, hir.rhs(n))
		nt := hir.tag(n)
		op_span := if (
			(
				nt == HK_ADD_CHECKED
				or nt == HK_SUB_CHECKED
				or nt == HK_MUL_CHECKED
				or nt == HK_DIV_CHECKED
				or nt == HK_MOD_CHECKED
			)
			and (self.stmt_span.start != 0 or self.stmt_span.end != 0)
		) {
			self.stmt_span.clone()
		} else {
			hir.span(n).clone()
		}
		acc = self.func.emit(self.cur, map_bin_op(nt), hir.ty(n), acc, rv, op_span)
		si -= 1
	}

	return acc
}

type BranchVal {
	val UInt32
	is_temp Bool
}

fn branch_tail_node(hir HirModule, node UInt32) UInt32 {
	var cur = node

	if cur != HIR_NONE and hir.tag(cur) == HK_BLOCK {
		cnt := hir.rhs(cur).to_int()
		if cnt == 0 { return HIR_NONE }

		cur = hir.extra[hir.lhs(cur).to_int() + cnt - 1]
		if hir.tag(cur) == HK_EXPR_STMT { cur = hir.lhs(cur) }
	}

	while (
		cur != HIR_NONE
		and (
			hir.tag(cur) == HK_NULLABLE_WRAP
			or hir.tag(cur) == HK_RES_OK
			or hir.tag(cur) == HK_RES_ERR
			or hir.tag(cur) == HK_IFACE_BOX
		)
	) {
		cur = hir.lhs(cur)
	}
	return cur
}

fn var LowerFn.lower_branch_val(
	hir HirModule,
	node UInt32,
) UInt32 => self.lower_branch_val_info(hir, node).val

fn branch_tail_is_temp(hir HirModule, temp_nodes Set[UInt32], node UInt32) Bool {
	var cur = node

	if cur != HIR_NONE and hir.tag(cur) == HK_BLOCK {
		cnt := hir.rhs(cur).to_int()
		if cnt == 0 { return false }

		cur = hir.extra[hir.lhs(cur).to_int() + cnt - 1]
		if hir.tag(cur) == HK_EXPR_STMT { cur = hir.lhs(cur) }
	}

	while cur != HIR_NONE {
		if temp_nodes.contains(
			cur
		) or hir.tag(cur) == HK_IF { return true }

		t := hir.tag(cur)

		if (
			t == HK_NULLABLE_WRAP
			or t == HK_RES_OK
			or t == HK_RES_ERR
			or t == HK_IFACE_BOX
		) {
			cur = hir.lhs(cur)
		} else {
			break
		}
	}

	return false
}

fn var LowerFn.lower_branch_val_info(hir HirModule, node UInt32) BranchVal {
	mark := self.pend_local.length()
	v := self.lower_branch_body(hir, node)
	kept := (
		self.drops_enabled
		and self.pend_local.length() > mark
		and branch_tail_is_temp(hir, self.temp_nodes, node)
	)
	if not self.func.is_terminated(self.cur) {
		self.release_temps(hir, mark, if kept { 1 } else { 0 }, hir.span(node).clone())
	}
	self.forget_temps(mark)
	return BranchVal(val: v, is_temp: kept)
}

fn var LowerFn.lower_branch_body(hir HirModule, node UInt32) UInt32 {
	if hir.tag(node) == HK_IF {
		return self.lower_expr(hir, node)
	}
	if hir.tag(node) != HK_BLOCK {
		return self.lower_expr(hir, node)
	}

	ex := hir.lhs(node).to_int()
	cnt := hir.rhs(node).to_int()

	for i in 0..(cnt - 1) {
		if self.func.is_terminated(self.cur) { return MIR_NONE }

		self.lower_stmt(hir, hir.extra[ex + i])
	}

	if cnt == 0 or self.func.is_terminated(
		self.cur
	) { return MIR_NONE }

	last := hir.extra[ex + cnt - 1]
	if hir.tag(last) == HK_EXPR_STMT {
		return self.lower_expr(hir, hir.lhs(last))
	}

	// A block that has a type ends in the expression it answers, whatever its node.
	if hir.ty(node) != TY_VOID { return self.lower_expr(hir, last) }

	self.lower_stmt(hir, last)
	return MIR_NONE
}

fn var LowerFn.lower_match(hir HirModule, node, ty UInt32, move span Span) UInt32 {
	scrut_h := hir.lhs(node)
	scrut_ty := hir.ty(scrut_h)
	scrut_v := self.lower_expr(hir, scrut_h)
	ex := hir.rhs(node).to_int()
	arm_count := hir.extra[ex].to_int()
	has_val := ty != TY_VOID
	res_loc := if has_val {
		self.func.add_local(ty)
	} else {
		0
	}
	merge_blk := self.func.new_block()
	var cursor = ex + 1

	for _ai in 0..arm_count {
		pkind := hir.extra[cursor]
		pval := hir.extra[cursor + 1]
		bc := hir.extra[cursor + 2].to_int()
		var lids = List[UInt32]()
		var fidxs = List[UInt32]()
		var bi = 0

		while bi < bc {
			lids.append(hir.extra[cursor + 3 + bi * 2])
			fidxs.append(hir.extra[cursor + 3 + bi * 2 + 1])
			bi += 1
		}

		body_h := hir.extra[cursor + 3 + bc * 2]
		cursor += 4 + bc * 2

		arm_blk := self.func.new_block()
		next_blk := self.func.new_block()

		if pkind == PAT_WILD {
			self.func.terminate(self.cur, MOP_JMP, arm_blk, 0, span.clone())
		} else {
			var cond = MIR_NONE

			if pkind == PAT_INT {
				cidx := self.func.add_int(hir.ints[pval.to_int()])
				cv := self.func.emit(
					self.cur,
					MOP_ICONST,
					scrut_ty,
					cidx,
					0,
					span.clone(),
				)
				cond = self.func.emit(
					self.cur,
					MOP_CMP_EQ,
					TY_BOOL,
					scrut_v,
					cv,
					span.clone(),
				)
			} else if pkind == PAT_BOOL {
				cv := self.func.emit(
					self.cur,
					MOP_BCONST,
					TY_BOOL,
					pval,
					0,
					span.clone(),
				)
				cond = self.func.emit(
					self.cur,
					MOP_CMP_EQ,
					TY_BOOL,
					scrut_v,
					cv,
					span.clone(),
				)
			} else if pkind == PAT_STR {
				sidx := self.func.add_string(hir.strings.get(pval).clone())
				sv := self.func.emit(
					self.cur,
					MOP_SCONST,
					TY_STRING,
					sidx,
					0,
					span.clone(),
				)
				cond = self.func.emit(
					self.cur,
					MOP_STR_EQ,
					TY_BOOL,
					scrut_v,
					sv,
					span.clone(),
				)
			} else if pkind == PAT_NULL {
				is_s := self.func.emit(
					self.cur,
					MOP_IS_NOT_NULL,
					TY_BOOL,
					scrut_v,
					0,
					span.clone(),
				)
				cond = self.func.emit(self.cur, MOP_NOT, TY_BOOL, is_s, 0, span.clone())
			} else if pkind == PAT_ENUM {
				tv := self.func.emit(
					self.cur,
					MOP_ENUM_TAG,
					TY_INT32,
					scrut_v,
					0,
					span.clone(),
				)
				cidx := self.func.add_int(pval.to_int())
				cv := self.func.emit(
					self.cur,
					MOP_ICONST,
					TY_INT32,
					cidx,
					0,
					span.clone(),
				)
				cond = self.func.emit(
					self.cur,
					MOP_CMP_EQ,
					TY_BOOL,
					tv,
					cv,
					span.clone(),
				)
			} else if pkind == PAT_OK {
				cond = self.func.emit(
					self.cur,
					MOP_RES_IS_OK,
					TY_BOOL,
					scrut_v,
					0,
					span.clone(),
				)
			} else if pkind == PAT_ERR {
				ok_v := self.func.emit(
					self.cur,
					MOP_RES_IS_OK,
					TY_BOOL,
					scrut_v,
					0,
					span.clone(),
				)
				cond = self.func.emit(self.cur, MOP_NOT, TY_BOOL, ok_v, 0, span.clone())
			} else if pkind == PAT_IFACE {
				cond = self.func.emit(
					self.cur,
					MOP_IFACE_IS,
					TY_BOOL,
					scrut_v,
					pval,
					span.clone(),
				)
			}

			bex := self.func.push_extra(arm_blk)
			_b2 := self.func.push_extra(next_blk)
			self.func.terminate(self.cur, MOP_BRIF, cond, bex, span.clone())
		}

		self.cur = arm_blk

		var arm_took = false

		for k in 0..bc {
			lid := lids[k]
			lty := self.func.local_types[lid.to_int()]
			var ext_v = MIR_NONE

			if pkind == PAT_ENUM {
				ext_v = self.func.emit(
					self.cur,
					MOP_ENUM_FIELD,
					lty,
					scrut_v,
					fidxs[k],
					span.clone(),
				)
			} else if pkind == PAT_OK {
				ext_v = self.func.emit(
					self.cur,
					MOP_RES_UNWRAP_OK,
					lty,
					scrut_v,
					0,
					span.clone(),
				)
			} else if pkind == PAT_ERR {
				ext_v = self.func.emit(
					self.cur,
					MOP_RES_UNWRAP_ERR,
					lty,
					scrut_v,
					0,
					span.clone(),
				)
			} else if pkind == PAT_IFACE {
				ext_v = self.func.emit(
					self.cur,
					MOP_IFACE_UNBOX,
					lty,
					scrut_v,
					0,
					span.clone(),
				)
			}

			if ext_v != MIR_NONE {
				_st := self.func.emit(
					self.cur,
					MOP_LOCAL_STORE,
					TY_VOID,
					lid,
					ext_v,
					span.clone(),
				)
				self.set_drop_flag(lid, true, span.clone())
			}

			if (
				lid.to_int() < self.owner_locals.length()
				and self.owner_locals[lid.to_int()]
			) {
				arm_took = true
			}
		}

		if (
			arm_took
			and hir.tag(scrut_h) == HK_LOCAL_GET
			and self.move_nodes.contains(node)
		) {
			target := self.move_targets.get(node) or hir.lhs(scrut_h)
			self.set_place_flags(target, false, span.clone())
		}

		if has_val {
			av := self.lower_branch_val(hir, body_h)

			if (
				not self.func.is_terminated(self.cur)
				and av != MIR_NONE
				and self.func.tys[av.to_int()] != TY_VOID
			) {
				av_owned := self.own_iface_val(hir, body_h, av, ty, span.clone())
				_s := self.func.emit(
					self.cur,
					MOP_LOCAL_STORE,
					TY_VOID,
					res_loc,
					av_owned,
					span.clone(),
				)
			}
		} else {
			self.lower_stmt(hir, body_h)
		}

		if not self.func.is_terminated(self.cur) {
			self.emit_arm_drops(hir, node, lids, span.clone())
			self.func.terminate(self.cur, MOP_JMP, merge_blk, 0, span.clone())
		}

		self.cur = next_blk
	}

	if not self.func.is_terminated(self.cur) {
		self.func.terminate(self.cur, MOP_JMP, merge_blk, 0, span.clone())
	}
	self.cur = merge_blk
	if has_val {
		return self.func.emit(self.cur, MOP_LOCAL_LOAD, ty, res_loc, 0, span)
	}

	return MIR_NONE
}

fn stub_extra2(var mf MirFunc, a, b UInt32) UInt32 {
	ex := mf.push_extra(a)
	_b := mf.push_extra(b)
	return ex
}

fn emit_stub_copy(var mf MirFunc, bb, v, ty UInt32, move span Span) UInt32 {
	if ty == MIR_TY_STRING {
		return mf.emit(bb, MOP_STR_CLONE, ty, v, 0, span)
	}
	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		return mf.emit(bb, MOP_LIST_CLONE, ty, v, 0, span)
	}
	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_SET_BASE {
		return mf.emit(bb, MOP_MAP_CLONE, ty, v, 0, span)
	}
	if ty >= MIR_TY_STRUCT_BASE or mir_is_bytes(ty) {
		return mf.emit(bb, MOP_VALUE_COPY, ty, v, 0, span)
	}

	return v
}

fn lower_builtin_stub(hir HirModule, var mf MirFunc, enable_drops Bool) Bool {
	base := mf.name.split("__M")[0]
	sp := mf.span.clone()

	if (
		(base == "map_from_entries" or base.ends_with("__map_from_entries"))
		and mf.param_count == 1
		and mf.local_types.length() >= 1
	) {
		p0_ty := mf.local_types[0]
		ret_ty := mf.ret_type
		if (
			p0_ty < MIR_TY_LIST_BASE
			or p0_ty >= MIR_TY_MAP_BASE
			or ret_ty < MIR_TY_MAP_BASE
			or ret_ty >= MIR_TY_SET_BASE
		) {
			return false
		}

		li := (p0_ty - MIR_TY_LIST_BASE).to_int()
		if li >= hir.list_elems.length() { return false }

		entry_ty := hir.list_elems[li]
		if entry_ty < MIR_TY_STRUCT_BASE or entry_ty >= MIR_TY_ENUM_BASE { return false }

		si := (entry_ty - MIR_TY_STRUCT_BASE).to_int()
		if si >= hir.structs.length() or hir.structs[si].field_types.length() < 2 {
			return false
		}

		kt := hir.structs[si].field_types[0]
		vt := hir.structs[si].field_types[1]
		entry := mf.new_block()
		cond_bb := mf.new_block()
		body_bb := mf.new_block()
		exit_bb := mf.new_block()
		out_loc := mf.add_local(ret_ty)
		idx_loc := mf.add_local(TY_INT)
		len_loc := mf.add_local(TY_INT)
		m0 := mf.emit(entry, MOP_MAP_NEW, ret_ty, 0, 0, sp.clone())
		_so := mf.emit(entry, MOP_LOCAL_STORE, TY_VOID, out_loc, m0, sp.clone())
		z0 := mf.emit(entry, MOP_ICONST, TY_INT, mf.add_int(0), 0, sp.clone())
		_si := mf.emit(entry, MOP_LOCAL_STORE, TY_VOID, idx_loc, z0, sp.clone())
		p0 := mf.emit(entry, MOP_LOCAL_LOAD, p0_ty, 0, 0, sp.clone())
		ln := mf.emit(entry, MOP_LIST_LEN, TY_INT, p0, 0, sp.clone())
		_sl := mf.emit(entry, MOP_LOCAL_STORE, TY_VOID, len_loc, ln, sp.clone())
		mf.terminate(entry, MOP_JMP, cond_bb, 0, sp.clone())

		iv := mf.emit(cond_bb, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, sp.clone())
		lv := mf.emit(cond_bb, MOP_LOCAL_LOAD, TY_INT, len_loc, 0, sp.clone())
		cmp := mf.emit(cond_bb, MOP_CMP_LT, TY_BOOL, iv, lv, sp.clone())
		mf.terminate(
			cond_bb,
			MOP_BRIF,
			cmp,
			stub_extra2(mf, body_bb, exit_bb),
			sp.clone(),
		)

		p0_b := mf.emit(body_bb, MOP_LOCAL_LOAD, p0_ty, 0, 0, sp.clone())
		iv_b := mf.emit(body_bb, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, sp.clone())
		ent := mf.emit(body_bb, MOP_LIST_GET, entry_ty, p0_b, iv_b, sp.clone())
		k_raw := mf.emit(body_bb, MOP_FIELD_GET, kt, ent, 0, sp.clone())
		v_raw := mf.emit(body_bb, MOP_FIELD_GET, vt, ent, 1, sp.clone())
		k_cp := emit_stub_copy(mf, body_bb, k_raw, kt, sp.clone())
		v_cp := emit_stub_copy(mf, body_bb, v_raw, vt, sp.clone())
		optr := mf.emit(body_bb, MOP_LOCAL_ADDR, ret_ty, out_loc, 0, sp.clone())
		_ms := mf.emit(
			body_bb,
			MOP_MAP_SET,
			TY_VOID,
			optr,
			stub_extra2(mf, k_cp, v_cp),
			sp.clone(),
		)
		one := mf.emit(body_bb, MOP_ICONST, TY_INT, mf.add_int(1), 0, sp.clone())
		nxt := mf.emit(body_bb, MOP_ADD_CHK, TY_INT, iv_b, one, sp.clone())
		_sn := mf.emit(body_bb, MOP_LOCAL_STORE, TY_VOID, idx_loc, nxt, sp.clone())
		mf.terminate(body_bb, MOP_JMP, cond_bb, 0, sp.clone())

		res := mf.emit(exit_bb, MOP_LOCAL_LOAD, ret_ty, out_loc, 0, sp.clone())
		mf.terminate(exit_bb, MOP_RET, res, 0, sp)
		mf.is_stub = false
		return true
	}

	if (
		base == "List__group_by"
		and mf.param_count == 2
		and mf.local_types.length() >= 2
	) {
		p0_ty := mf.local_types[0]
		p1_ty := mf.local_types[1]
		ret_ty := mf.ret_type
		if (
			p0_ty < MIR_TY_LIST_BASE
			or p0_ty >= MIR_TY_MAP_BASE
			or ret_ty < MIR_TY_MAP_BASE
			or ret_ty >= MIR_TY_SET_BASE
		) {
			return false
		}

		li := (p0_ty - MIR_TY_LIST_BASE).to_int()
		mi := (ret_ty - MIR_TY_MAP_BASE).to_int()
		if li >= hir.list_elems.length() or mi >= hir.map_keys.length() { return false }

		et := hir.list_elems[li]
		kt := hir.map_keys[mi]
		vt := hir.map_vals[mi]
		entry := mf.new_block()
		cond_bb := mf.new_block()
		body_bb := mf.new_block()
		hit_bb := mf.new_block()
		miss_bb := mf.new_block()
		step_bb := mf.new_block()
		exit_bb := mf.new_block()
		out_loc := mf.add_local(ret_ty)
		idx_loc := mf.add_local(TY_INT)
		len_loc := mf.add_local(TY_INT)
		k_loc := mf.add_local(kt)
		b_loc := mf.add_local(vt)
		m0 := mf.emit(entry, MOP_MAP_NEW, ret_ty, 0, 0, sp.clone())
		_so := mf.emit(entry, MOP_LOCAL_STORE, TY_VOID, out_loc, m0, sp.clone())
		z0 := mf.emit(entry, MOP_ICONST, TY_INT, mf.add_int(0), 0, sp.clone())
		_si := mf.emit(entry, MOP_LOCAL_STORE, TY_VOID, idx_loc, z0, sp.clone())
		p0 := mf.emit(entry, MOP_LOCAL_LOAD, p0_ty, 0, 0, sp.clone())
		ln := mf.emit(entry, MOP_LIST_LEN, TY_INT, p0, 0, sp.clone())
		_sl := mf.emit(entry, MOP_LOCAL_STORE, TY_VOID, len_loc, ln, sp.clone())
		mf.terminate(entry, MOP_JMP, cond_bb, 0, sp.clone())

		iv := mf.emit(cond_bb, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, sp.clone())
		lv := mf.emit(cond_bb, MOP_LOCAL_LOAD, TY_INT, len_loc, 0, sp.clone())
		cmp := mf.emit(cond_bb, MOP_CMP_LT, TY_BOOL, iv, lv, sp.clone())
		mf.terminate(
			cond_bb,
			MOP_BRIF,
			cmp,
			stub_extra2(mf, body_bb, exit_bb),
			sp.clone(),
		)

		p0_b := mf.emit(body_bb, MOP_LOCAL_LOAD, p0_ty, 0, 0, sp.clone())
		iv_b := mf.emit(body_bb, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, sp.clone())
		item := mf.emit(body_bb, MOP_LIST_GET, et, p0_b, iv_b, sp.clone())
		fn_v := mf.emit(body_bb, MOP_LOCAL_LOAD, p1_ty, 1, 0, sp.clone())
		cex := mf.push_extra(1)
		_ca := mf.push_extra(item)
		kv := mf.emit(body_bb, MOP_INDIRECT_CALL, kt, fn_v, cex, sp.clone())
		_sk := mf.emit(body_bb, MOP_LOCAL_STORE, TY_VOID, k_loc, kv, sp.clone())
		out_v := mf.emit(body_bb, MOP_LOCAL_LOAD, ret_ty, out_loc, 0, sp.clone())
		kv_h := mf.emit(body_bb, MOP_LOCAL_LOAD, kt, k_loc, 0, sp.clone())
		has := mf.emit(body_bb, MOP_MAP_CONTAINS, TY_BOOL, out_v, kv_h, sp.clone())
		mf.terminate(
			body_bb,
			MOP_BRIF,
			has,
			stub_extra2(mf, hit_bb, miss_bb),
			sp.clone(),
		)

		item_cp1 := emit_stub_copy(mf, hit_bb, item, et, sp.clone())
		optr1 := mf.emit(hit_bb, MOP_LOCAL_ADDR, ret_ty, out_loc, 0, sp.clone())
		kv_1 := mf.emit(hit_bb, MOP_LOCAL_LOAD, kt, k_loc, 0, sp.clone())
		bptr := mf.emit(hit_bb, MOP_MAP_ELEM_ADDR, vt, optr1, kv_1, sp.clone())
		_ap1 := mf.emit(hit_bb, MOP_LIST_APPEND, TY_VOID, bptr, item_cp1, sp.clone())
		if enable_drops {
			_dk := mf.emit(hit_bb, MOP_DROP, kt, k_loc, MIR_NONE, sp.clone())
		}
		mf.terminate(hit_bb, MOP_JMP, step_bb, 0, sp.clone())

		item_cp2 := emit_stub_copy(mf, miss_bb, item, et, sp.clone())
		nl := mf.emit(miss_bb, MOP_LIST_NEW, vt, 0, 0, sp.clone())
		_sb := mf.emit(miss_bb, MOP_LOCAL_STORE, TY_VOID, b_loc, nl, sp.clone())
		bl_ptr := mf.emit(miss_bb, MOP_LOCAL_ADDR, vt, b_loc, 0, sp.clone())
		_ap2 := mf.emit(miss_bb, MOP_LIST_APPEND, TY_VOID, bl_ptr, item_cp2, sp.clone())
		optr2 := mf.emit(miss_bb, MOP_LOCAL_ADDR, ret_ty, out_loc, 0, sp.clone())
		kv_2 := mf.emit(miss_bb, MOP_LOCAL_LOAD, kt, k_loc, 0, sp.clone())
		bv := mf.emit(miss_bb, MOP_LOCAL_LOAD, vt, b_loc, 0, sp.clone())
		_ms2 := mf.emit(
			miss_bb,
			MOP_MAP_SET,
			TY_VOID,
			optr2,
			stub_extra2(mf, kv_2, bv),
			sp.clone(),
		)
		mf.terminate(miss_bb, MOP_JMP, step_bb, 0, sp.clone())

		iv_s := mf.emit(step_bb, MOP_LOCAL_LOAD, TY_INT, idx_loc, 0, sp.clone())
		one := mf.emit(step_bb, MOP_ICONST, TY_INT, mf.add_int(1), 0, sp.clone())
		nxt := mf.emit(step_bb, MOP_ADD_CHK, TY_INT, iv_s, one, sp.clone())
		_sn := mf.emit(step_bb, MOP_LOCAL_STORE, TY_VOID, idx_loc, nxt, sp.clone())
		mf.terminate(step_bb, MOP_JMP, cond_bb, 0, sp.clone())

		res := mf.emit(exit_bb, MOP_LOCAL_LOAD, ret_ty, out_loc, 0, sp.clone())
		mf.terminate(exit_bb, MOP_RET, res, 0, sp)
		mf.is_stub = false
		return true
	}

	return false
}

fn lower_one_func(
	hir HirModule,
	f HirFunc,
	facts FnOwnFacts,
	enable_drops Bool,
	panic_fn UInt32,
	closes List[UnwindClose],
	int_list_ty UInt32,
	var funcs List[MirFunc],
	move shared LowerShared,
) LowerShared {
	ltypes := if f.is_extern { f.param_types.clone() } else { f.local_types.clone() }
	errno_inner := if f.is_extern and f.is_c_abi { hir_c_errno_inner(hir, f.ret_type) } else { 0 }
	mf_ret := if errno_inner != 0 { errno_inner } else { f.ret_type }
	var mf = mir_func_new(
		f.name.clone(),
		f.exported,
		f.param_names.length().to_uint32() or 0,
		ltypes,
		mf_ret,
	)

	// An operation of @std/c.ms is lowered to instructions at each call, so it names no
	// symbol to declare: it stays a function without blocks, which the emitters skip.
	mf.is_extern = (f.is_extern or f.is_abstract) and f.c_op == C_OP_NONE
	mf.c_abi = f.is_c_abi
	mf.variadic = f.is_variadic or f.variadic_fixed >= 0
	mf.nfixed = if f.variadic_fixed >= 0 { f.variadic_fixed } else { f.param_types.length() }
	mf.param_is_var = f.param_is_var.clone()
	mf.recv_move = (
		f.recv_move
		or (not f.param_modes.is_empty() and f.param_modes[0] == 1)
	)
	mf.local_is_ptr = f.local_is_ptr.clone()
	mf.span = f.span.clone()
	mf.display = f.display.clone()

	if f.is_extern or f.is_abstract or f.body == HIR_NONE {
		funcs.append(mf)
		return shared
	}

	mf.is_stub = (
		f.is_stdlib
		and hir.tags[f.body.to_int()] == HK_BLOCK
		and hir.b[f.body.to_int()] == 0
	)

	if mf.is_stub and lower_builtin_stub(hir, mf, enable_drops) {
		funcs.append(mf)
		return shared
	}

	entry := mf.new_block()
	var lf = LowerFn(
		mf,
		entry,
		List[UInt32](),
		List[UInt32](),
		shared: shared,
		drops_enabled: enable_drops,
		owner_locals: facts.owner_locals.clone(),
		panic_fn: panic_fn,
		int_list_ty: int_list_ty,
		owned_boxes: facts.owned_boxes.clone(),
		owned_closures: facts.owned_closures.clone(),
		temp_field_moves: facts.temp_field_moves.clone(),
		err_only_temps: facts.err_only_temps.clone(),
		err_only_locals: facts.err_only_locals.clone(),
		func_ret_borrow: f.ret_borrow,
	)
	for pi in 0..f.param_types.length() {
		if pi >= f.param_modes.length() or f.param_modes[pi] != 1 {
			lf.borrowed_params.add(pi.to_uint32() or 0)
		}
	}
	for n in facts.temp_nodes {
		lf.temp_nodes.add(n)
	}
	for n in facts.copy_nodes {
		lf.copy_nodes.add(n)
	}
	for n in facts.unwind_nodes {
		lf.unwind_nodes.add(n)
	}

	for site in facts.unwind_drops {
		key := site.hir_node
		kept := lf.unwind_drops.get(key) or List[DropSite]()
		var list = kept.clone()
		list.append(site.clone())
		lf.unwind_drops[key] = list
	}

	for uc in closes {
		lf.unwind_closes[uc.local] = uc.stmt
	}
	for mn in facts.move_nodes {
		lf.move_nodes[mn] = true
	}
	lf.move_targets = facts.move_targets.clone()
	for sc in facts.skip_closes {
		lf.skip_closes[sc] = true
	}
	lf.cond_closes = facts.cond_closes.clone()

	for site in facts.exit_drops {
		key := site.hir_node
		existing := lf.exit_drops.get(key)
		var list = List[DropSite]()
		if existing != null { list = existing.clone() }
		list.append(site.clone())
		lf.exit_drops[key] = list
	}

	for site in facts.overwrite_drops {
		key := site.hir_node
		existing := lf.overwrite_drops.get(key)
		var list = List[DropSite]()
		if existing != null { list = existing.clone() }
		list.append(site.clone())
		lf.overwrite_drops[key] = list
	}

	lf.place_parent = facts.place_parent.clone()
	lf.place_field = facts.place_field.clone()
	for _p in 0..lf.place_parent.length() {
		lf.place_children.append(List[UInt32]())
	}

	for p in 0..lf.place_parent.length() {
		parent := lf.place_parent[p]
		if parent == PLACE_NONE or parent.to_int() >= lf.place_children.length() { continue }

		pu := p.to_uint32() or 0
		lf.place_children[parent.to_int()].append(pu)
		lf.place_child_map[place_child_key(parent, lf.place_field[p])] = pu
	}

	for lid in 0..facts.needs_drop_flag.length() {
		if not facts.needs_drop_flag[lid] { continue }

		fid := lf.func.local_types.length().to_uint32() or 0
		lf.func.local_types.append(TY_BOOL)
		if not lf.func.local_is_ptr.is_empty() {
			lf.func.local_is_ptr.append(false)
		}

		lu := lid.to_uint32() or 0
		lf.drop_flags[lu] = fid

		root := lf.place_root(lu).to_int()
		init_v := lf.func.emit(
			lf.cur,
			MOP_BCONST,
			TY_BOOL,
			if root < f.param_names.length() { 1 } else { 0 },
			0,
			span_none(),
		)
		_s := lf.func.emit(lf.cur, MOP_LOCAL_STORE, TY_VOID, fid, init_v, span_none())
	}

	lf.max_declared_lid = f.param_names.length().to_uint32() or 0
	lf.user_locals = f.local_names.map(n => not n.starts_with("__"))

	if mir_is_result(f.ret_type) {
		f_eri := (f.ret_type - MIR_TY_RESULT_BASE).to_int()

		if f_eri < hir.result_errs.length() {
			fn_err_ty := hir.result_errs[f_eri]
			var need_close_err = false
			var need_incompat = false

			for cret_ty in lf.shared.close_ret_tys.values() {
				if mir_is_result(cret_ty) {
					c_eri := (cret_ty - MIR_TY_RESULT_BASE).to_int()

					if c_eri < hir.result_errs.length() {
						if hir.result_errs[c_eri] == fn_err_ty {
							need_close_err = true
						} else {
							need_incompat = true
						}
					}
				}
			}

			if need_close_err {
				lf.ensure_close_err_slot(fn_err_ty)
			}
			if need_incompat { lf.ensure_incompat_close_err_slot() }
		}
	}

	lf.lower_stmt(hir, f.body)

	if not lf.deferred_init_flags.is_empty() {
		before := lf.func.blocks[0].insts.length()

		for dfid in lf.deferred_init_flags {
			z := lf.func.emit(0, MOP_BCONST, TY_BOOL, 0, 0, span_none())
			_st := lf.func.emit(0, MOP_LOCAL_STORE, TY_VOID, dfid, z, span_none())
		}

		insts := lf.func.blocks[0].insts.clone()
		var reordered = (before..insts.length()).map(k => insts[k])
		reordered.extend((0..before).map(k => insts[k]))
		lf.func.blocks[0].insts = reordered
	}

	if not lf.func.is_terminated(lf.cur) {
		is_void_res := (
			mir_is_result(f.ret_type)
			and (
				f.ret_type
				- MIR_TY_RESULT_BASE
			).to_int() < hir.result_oks.length()
			and hir.result_oks[
				(f.ret_type - MIR_TY_RESULT_BASE).to_int()
			] == TY_VOID
		)

		if is_void_res {
			ok_v := lf.func.emit(
				lf.cur,
				MOP_RES_OK,
				f.ret_type,
				MIR_NONE,
				0,
				span_none(),
			)
			lf.emit_ret_with_close_err(ok_v, span_none())
		} else {
			lf.func.terminate(lf.cur, MOP_RET, MIR_NONE, 0, span_none())
		}
	}

	shared_back := lf.shared
	lf.shared = LowerShared()
	lf.func.owner_locals = lf.owner_locals.clone()

	out_fn := lf.func
	lf.func = mir_func_new("", false, 0, [], 0)
	funcs.append(out_fn)
	return shared_back
}

fn func_uses_runtime(f MirFunc) Bool {
	if not f.strings.is_empty() { return true }

	for op in f.ops {
		if (
			op == MOP_PRINT_STR
			or op == MOP_PRINT_INT
			or op == MOP_SCONST
			or op >= MOP_STR_CONCAT
		) {
			return true
		}
	}
	return false
}

// A function with no parameters that returns the default value `expr` of a field.
fn expr_has_free_local(hir HirModule, node UInt32, var defined Set[UInt32]) Bool {
	if node == HIR_NONE { return false }

	tag := hir.tag(node)
	if tag == HK_LOCAL_GET or tag == HK_LOCAL_ADDR {
		return not defined.contains(hir.lhs(node))
	}

	if tag == HK_LOCAL_DEF {
		if expr_has_free_local(hir, hir.rhs(node), defined) { return true }

		defined.add(hir.lhs(node))
		return false
	}

	if tag == HK_BLOCK {
		ex := hir.lhs(node).to_int()
		cnt := hir.rhs(node).to_int()
		for i in 0..cnt {
			if expr_has_free_local(hir, hir.extra[ex + i], defined) { return true }
		}
		return false
	}

	if tag == HK_EXPR_STMT or tag == HK_CLOSURE {
		target := if tag == HK_CLOSURE {
			hir.rhs(node)
		} else {
			hir.lhs(node)
		}
		return expr_has_free_local(hir, target, defined)
	}

	if tag == HK_CALL or tag == HK_STRUCT_INIT {
		ex := hir.rhs(node).to_int()
		cnt := hir.extra[ex].to_int()
		for i in 0..cnt {
			if expr_has_free_local(hir, hir.extra[ex + 1 + i], defined) { return true }
		}
		return false
	}

	if tag == HK_LIST_LIT {
		ex := hir.lhs(node).to_int()
		cnt := hir.rhs(node).to_int()
		for i in 0..cnt {
			if expr_has_free_local(hir, hir.extra[ex + i], defined) { return true }
		}
		return false
	}

	if (
		tag == HK_ADD_CHECKED
		or tag == HK_SUB_CHECKED
		or tag == HK_MUL_CHECKED
		or tag == HK_DIV_CHECKED
		or tag == HK_MOD_CHECKED
	) {
		return (
			expr_has_free_local(hir, hir.lhs(node), defined)
			or expr_has_free_local(hir, hir.rhs(node), defined)
		)
	}

	return false
}

fn collect_default_locals(hir HirModule, node UInt32, var ltypes List[UInt32]) Void {
	if node == HIR_NONE { return }

	tag := hir.tag(node)

	if tag == HK_LOCAL_DEF {
		lid := hir.lhs(node).to_int()
		rhs := hir.rhs(node)
		while ltypes.length() <= lid {
			ltypes.append(TY_INT)
		}
		ltypes[lid] = hir.ty(rhs)
		collect_default_locals(hir, rhs, ltypes)
		return
	}

	if tag == HK_BLOCK {
		ex := hir.lhs(node).to_int()
		cnt := hir.rhs(node).to_int()
		for i in 0..cnt {
			collect_default_locals(hir, hir.extra[ex + i], ltypes)
		}
		return
	}

	if tag == HK_EXPR_STMT {
		collect_default_locals(hir, hir.lhs(node), ltypes)
		return
	}

	if tag == HK_CALL or tag == HK_STRUCT_INIT {
		ex := hir.rhs(node).to_int()
		cnt := hir.extra[ex].to_int()
		for i in 0..cnt {
			collect_default_locals(hir, hir.extra[ex + 1 + i], ltypes)
		}
		return
	}

	if tag == HK_LIST_LIT {
		ex := hir.lhs(node).to_int()
		cnt := hir.rhs(node).to_int()
		for i in 0..cnt {
			collect_default_locals(hir, hir.extra[ex + i], ltypes)
		}
	}
}

fn lower_default_func(
	hir HirModule,
	name String,
	expr,
	ret,
	struct_ty UInt32,
	earlier_tys List[UInt32],
	var funcs List[MirFunc],
	move shared LowerShared,
) LowerShared {
	var ltypes = List[UInt32]()
	ltypes.append(struct_ty)
	ltypes.extend(earlier_tys)
	collect_default_locals(hir, expr, ltypes)

	var mf = mir_func_new(name.clone(), false, 1, ltypes, ret)
	mf.param_is_var = [true]

	entry := mf.new_block()
	var lf = LowerFn(mf, entry, List[UInt32](), List[UInt32](), shared: shared)

	if not earlier_tys.is_empty() {
		rec_v := lf.func.emit(lf.cur, MOP_LOCAL_LOAD, struct_ty, 0, 0, span_none())

		for k in 0..earlier_tys.length() {
			fv := lf.func.emit(
				lf.cur,
				MOP_FIELD_GET,
				earlier_tys[k],
				rec_v,
				k.to_uint32() or 0,
				span_none(),
			)
			_st := lf.func.emit(
				lf.cur,
				MOP_LOCAL_STORE,
				TY_VOID,
				(k + 1).to_uint32() or 0,
				fv,
				span_none(),
			)
		}
	}

	val := lf.lower_expr(hir, expr)
	lf.func.terminate(
		lf.cur,
		MOP_RET,
		if ret == TY_VOID { MIR_NONE } else { val },
		0,
		span_none(),
	)

	shared_back := lf.shared
	lf.shared = LowerShared()

	out_fn := lf.func
	lf.func = mir_func_new("", false, 0, [], 0)
	funcs.append(out_fn)
	return shared_back
}

fn is_hir_json_tree(hir HirModule, ty UInt32) Bool {
	if ty < MIR_TY_ENUM_BASE or ty >= MIR_TY_LIST_BASE { return false }

	ei := (ty - MIR_TY_ENUM_BASE).to_int()
	if ei >= hir.enums.length() { return false }

	en := hir.enums[ei]
	if (
		not en.name.ends_with("JsonValue")
		or en.case_names.length() != 6
		or en.flat_field_types.length() != 5
	) {
		return false
	}

	for c in 0..6 {
		if en.case_flat_offsets[c].to_int() != (if c == 0 { 0 } else { c - 1 }) {
			return false
		}
	}
	return true
}

fn ensure_json_w_value_extern(
	var funcs List[MirFunc],
	var by_ty Map[UInt32, UInt32],
	tree_ty UInt32,
) UInt32 {
	existing := by_ty.get(tree_ty)
	if existing != null { return existing }

	fid := funcs.length().to_uint32() or 0
	var ef = mir_func_new(
		f"msstd_json_w_value__M{tree_ty}",
		false,
		2,
		[TY_INT, tree_ty],
		TY_UINT8,
	)
	ef.is_extern = true
	ef.param_is_var = [true, false]
	funcs.append(ef)
	by_ty[tree_ty] = fid
	return fid
}

// `void (*to_text)(const void *value, MsString *out)`: calls `T.to_string` and moves
// the result into `*out`.
fn lower_shape_text_hook(ty, to_string_fid UInt32) MirFunc {
	var mf = mir_func_new(f"__shape_text_{ty}", false, 2, [ty, TY_STRING], TY_VOID)
	mf.param_is_var = [true, true]

	bb := mf.new_block()
	sp := span_none()
	self_v := mf.emit(bb, MOP_LOCAL_LOAD, ty, 0, 0, sp.clone())
	cex := mf.push_extra(1)
	_ca := mf.push_extra(self_v)
	txt := mf.emit(bb, MOP_CALL, TY_STRING, to_string_fid, cex, sp.clone())
	_st := mf.emit(bb, MOP_LOCAL_STORE, TY_VOID, 1, txt, sp.clone())
	mf.terminate(bb, MOP_RET, MIR_NONE, 0, sp)
	return mf
}

// `uint8_t (*json_encode)(const void *value, void *writer)`: calls `T.to_json`, writes
// the returned `JsonValue` through `msstd_json_w_value`, and drops it.
fn lower_shape_json_hook(ty, tree_ty, to_json_fid, w_value_fid UInt32) MirFunc {
	var mf = mir_func_new(f"__shape_json_{ty}", false, 2, [ty, TY_INT], TY_UINT8)
	mf.param_is_var = [true, true]

	bb := mf.new_block()
	sp := span_none()
	self_v := mf.emit(bb, MOP_LOCAL_LOAD, ty, 0, 0, sp.clone())
	cex := mf.push_extra(1)
	_ca := mf.push_extra(self_v)
	tree_v := mf.emit(bb, MOP_CALL, tree_ty, to_json_fid, cex, sp.clone())
	hloc := mf.add_local(tree_ty)
	_hs := mf.emit(bb, MOP_LOCAL_STORE, TY_VOID, hloc, tree_v, sp.clone())
	wptr := mf.emit(bb, MOP_LOCAL_ADDR, TY_INT, 1, 0, sp.clone())
	hval := mf.emit(bb, MOP_LOCAL_LOAD, tree_ty, hloc, 0, sp.clone())
	wex := mf.push_extra(2)
	_wa0 := mf.push_extra(wptr)
	_wa1 := mf.push_extra(hval)
	status := mf.emit(bb, MOP_CALL, TY_UINT8, w_value_fid, wex, sp.clone())
	_hd := mf.emit(bb, MOP_DROP, tree_ty, hloc, MIR_NONE, sp.clone())
	mf.terminate(bb, MOP_RET, status, 0, sp)
	return mf
}

// `uint8_t (*eq)(const uint8_t *a, const uint8_t *b)`: calls `T.equals` on the two
// slot values and returns 0 or 1.
fn lower_desc_eq_hook(ty, eq_fid UInt32) MirFunc {
	var mf = mir_func_new(f"__desc_eq_{ty}", false, 2, [ty, ty], TY_UINT8)
	mf.param_is_var = [true, true]

	bb := mf.new_block()
	sp := span_none()
	va := mf.emit(bb, MOP_LOCAL_LOAD, ty, 0, 0, sp.clone())
	vb := mf.emit(bb, MOP_LOCAL_LOAD, ty, 1, 0, sp.clone())
	cex := mf.push_extra(2)
	_ca0 := mf.push_extra(va)
	_ca1 := mf.push_extra(vb)
	eq_b := mf.emit(bb, MOP_CALL, TY_BOOL, eq_fid, cex, sp.clone())
	eq_u8 := mf.emit(bb, MOP_CAST, TY_UINT8, eq_b, TY_UINT8, sp.clone())
	mf.terminate(bb, MOP_RET, eq_u8, 0, sp)
	return mf
}

// `int64_t (*hash)(const uint8_t *slot)`: calls `T.hash` on the slot value.
fn lower_desc_hash_hook(ty, hash_fid UInt32) MirFunc {
	var mf = mir_func_new(f"__desc_hash_{ty}", false, 1, [ty], TY_INT)
	mf.param_is_var = [true]

	bb := mf.new_block()
	sp := span_none()
	va := mf.emit(bb, MOP_LOCAL_LOAD, ty, 0, 0, sp.clone())
	cex := mf.push_extra(1)
	_ca := mf.push_extra(va)
	hv := mf.emit(bb, MOP_CALL, TY_INT, hash_fid, cex, sp.clone())
	mf.terminate(bb, MOP_RET, hv, 0, sp)
	return mf
}

// The function type `F` of a `CFn[F]`, or 0 for any other type.
fn hir_c_fn_sig(hir HirModule, ty UInt32) UInt32 {
	if not is_struct_ty(ty) { return 0 }

	st := hir.structs[struct_idx(ty)]
	if not st.is_c_fn or st.type_args.length() != 1 { return 0 }

	return st.type_args[0]
}

// The C-convention entry of `target`, which `c_fn(target)` hands to C: it checks the
// thread first (`msrt_c_callback_enter`), then calls `target` with the C arguments.
fn lower_c_entry(hir HirModule, target HirFunc, enter_fn UInt32) MirFunc {
	// C passes a pointer as its address, where a function of ours takes a `Ptr` record:
	// the entry takes the address and makes the record.
	is_word := target.param_types.map(
		t => is_struct_ty(t) and hir.structs[struct_idx(t)].is_word
	)
	ret_word := (
		is_struct_ty(target.ret_type)
		and hir.structs[struct_idx(target.ret_type)].is_word
	)
	var mf = mir_func_new(
		f"__cfn_{target.name}",
		false,
		target.param_names.length().to_uint32() or 0,
		(0..target.param_types.length()).map(
			k => if is_word[k] { TY_INT } else { target.param_types[k] }
		),
		if ret_word { TY_INT } else { target.ret_type },
	)
	mf.span = target.span.clone()

	entry := mf.new_block()
	var lf = LowerFn(mf, entry, List[UInt32](), List[UInt32]())
	span := target.span.clone()
	gex := lf.func.push_extra(0)
	_guard := lf.func.emit(lf.cur, MOP_CALL, TY_VOID, enter_fn, gex, span.clone())
	var args = List[UInt32]()

	for k in 0..target.param_types.length() {
		raw := lf.func.emit(
			lf.cur,
			MOP_LOCAL_LOAD,
			if is_word[k] { TY_INT } else { target.param_types[k] },
			k.to_uint32() or 0,
			0,
			span.clone(),
		)
		args.append(
			if is_word[k] {
				lf.c_pointer(target.param_types[k], raw, span.clone())
			} else {
				raw
			}
		)
	}

	mex := lf.func.push_extra(args.length().to_uint32() or 0)
	for a in args {
		_p := lf.func.push_extra(a)
	}

	result := lf.func.emit(
		lf.cur,
		MOP_CALL,
		target.ret_type,
		target.id,
		mex,
		span.clone(),
	)
	ret_v := if target.ret_type == TY_VOID {
		MIR_NONE
	} else if ret_word {
		lf.c_address(result, span.clone())
	} else {
		result
	}
	lf.func.terminate(lf.cur, MOP_RET, ret_v, 0, span)
	return lf.func
}

// The callee-less signature of function type `sig`, for calls through a `CFn[sig]`:
// the first argument of a call is the address, the rest are `sig`'s parameters.
fn lower_c_call_sig(hir HirModule, sig UInt32, index Int) MirFunc {
	fi := fn_ty_idx(sig)
	ptypes := hir.fn_sig_params[fi].clone()
	var mf = mir_func_new(
		f"__c_call_{index}",
		false,
		ptypes.length().to_uint32() or 0,
		ptypes,
		hir.fn_sig_rets[fi],
	)
	mf.is_extern = true
	mf.c_abi = true
	mf.c_indirect = true
	return mf
}

// The adapter of the plain function `target`: every function value takes its
// environment first, which a plain function has no use for, so the adapter takes it and
// forwards the remaining parameters. There is one per function, however often it is
// used as a value.
fn lower_adapter(hir HirModule, target HirFunc) MirFunc {
	var ltypes = [TY_INT]
	ltypes.extend(target.param_types.clone())

	var mf = mir_func_new(
		f"__fnref_{target.name}",
		false,
		(target.param_names.length() + 1).to_uint32() or 0,
		ltypes,
		target.ret_type,
	)
	var vars = [true]
	for k in 0..target.param_names.length() {
		vars.append(k < target.param_is_var.length() and target.param_is_var[k])
	}
	mf.param_is_var = vars.clone()
	mf.span = target.span.clone()

	entry := mf.new_block()
	var lf = LowerFn(mf, entry, List[UInt32](), List[UInt32]())
	span := target.span.clone()
	var args = List[UInt32]()

	for k in 0..target.param_names.length() {
		local := (k + 1).to_uint32() or 0
		args.append(
			if vars[k + 1] {
				lf.func.emit(
					lf.cur,
					MOP_LOCAL_ADDR,
					target.param_types[k],
					local,
					0,
					span.clone(),
				)
			} else {
				lf.func.emit(
					lf.cur,
					MOP_LOCAL_LOAD,
					target.param_types[k],
					local,
					0,
					span.clone(),
				)
			}
		)
	}

	mex := lf.func.push_extra(args.length().to_uint32() or 0)
	for a in args {
		_p := lf.func.push_extra(a)
	}

	result := if target.raw_ret_type == 0 {
		lf.func.emit(lf.cur, MOP_CALL, target.ret_type, target.id, mex, span.clone())
	} else {
		lf.lower_status_call(
			hir,
			target.id,
			mex,
			target.raw_ret_type,
			target.ret_type,
			span.clone(),
		)
	}
	lf.func.terminate(
		lf.cur,
		MOP_RET,
		if target.ret_type == TY_VOID { MIR_NONE } else { result },
		0,
		span,
	)
	return lf.func
}

export fn lower_hir(hir HirModule) MirModule {
	return lower_hir_with_own(hir, OwnResult([], []), false)
}

export fn lower_hir_with_own(
	hir HirModule,
	own OwnResult,
	enable_drops Bool,
) MirModule {
	var facts_by_fn = Map[UInt32, Int]()
	for i in 0..own.funcs.length() {
		facts_by_fn[own.funcs[i].fn_id] = i
	}

	// An adapter follows the checked functions, one per function used as a value.
	var adapters = Map[UInt32, UInt32]()
	var adapted = List[HirFunc]()

	for n in 1..hir.tags.length() {
		if hir.tags[n] != HK_FN_VALUE or adapters.contains(
			hir.a[n]
		) { continue }

		adapters[hir.a[n]] = (hir.funcs.length() + adapted.length()).to_uint32() or 0
		adapted.append(hir.funcs[hir.a[n].to_int()].clone())
	}

	// The runtime's test, pause and resume of the cancel state, when the checker made
	// them.
	var unwinding_fns = List[UInt32]()
	for name in [
		"msrt_unwinding", "msrt_unwinding_pause", "msrt_unwinding_resume",
		"msrt_shield_enter", "msrt_shield_exit"
	] {
		for f in hir.funcs {
			if f.is_extern and f.name == name {
				unwinding_fns.append(f.id)
			}
		}
	}

	var panic_fn = MIR_NONE
	var c_errno_fn = MIR_NONE
	var c_last_error_fn = MIR_NONE

	for f in hir.funcs {
		if f.is_extern and f.name == "msrt_panic" {
			panic_fn = f.id
		} else if f.is_extern and f.name == "msrt_c_errno" {
			c_errno_fn = f.id
		} else if f.is_extern and f.name == "msrt_c_last_error" {
			c_last_error_fn = f.id
		}
	}

	// The runtime functions with a MIR instruction of their own (scalar_ops.ms).
	var scalar_fns = Map[UInt32, UInt8]()
	table := scalar_op_table()
	for f in hir.funcs {
		if f.is_extern and table.contains(f.name) { scalar_fns[f.id] = table[f.name] }
	}

	var closes_of = Map[UInt32, List[UnwindClose]]()

	for uc in hir.unwind_closes {
		var mine = (closes_of.get(uc.func) or List[UnwindClose]()).clone()
		mine.append(uc.clone())
		closes_of[uc.func] = mine
	}

	var list_elems = hir.list_elems.clone()
	var int_list_idx = -1

	for i in 0..list_elems.length() {
		if list_elems[i] == TY_INT {
			int_list_idx = i
			break
		}
	}

	if int_list_idx < 0 {
		int_list_idx = list_elems.length()
		list_elems.append(TY_INT)
	}

	int_list_ty := MIR_TY_LIST_BASE + (int_list_idx.to_uint32() or 0)
	var fn_by_name = Map[String, UInt32]()
	for f in hir.funcs {
		if not f.param_modes.is_empty() and f.param_modes[0] == 1 {
			fn_by_name[f.name.clone()] = f.id
		}
	}

	var close_fns = Map[UInt32, UInt32]()
	var close_ret_tys = Map[UInt32, UInt32]()
	var st_base UInt32 = 100

	for s in hir.structs {
		if s.is_iface { continue }

		cfid := fn_by_name.get(f"{s.name}__close")
		if cfid == null { continue }

		sty := st_base + s.id
		close_fns[sty] = cfid
		close_ret_tys[sty] = hir.funcs[cfid.to_int()].ret_type
	}

	var scope_close_local = Map[UInt32, UInt32]()
	for i in 0..hir.scope_closes.length() {
		scope_close_local[hir.scope_closes[i]] = hir.scope_close_locals[i]
	}

	// `c_fn(f)` and calls through a `CFn[F]` need functions of their own: the entry C
	// calls for each `f`, and one callee-less signature for each `F`.
	var c_enter_fn = MIR_NONE
	for f in hir.funcs {
		if f.is_extern and f.name == "msrt_c_callback_enter" { c_enter_fn = f.id }
	}

	var c_entries = Map[UInt32, UInt32]()
	var c_entry_targets = List[HirFunc]()
	var c_sig_types = List[UInt32]()
	var c_calls = Map[UInt32, UInt32]()
	c_base := (hir.funcs.length() + adapted.length()).to_uint32() or 0

	for n in 1..hir.tags.length() {
		if hir.tags[n] == HK_CALL {
			callee := hir.a[n].to_int()
			if hir.funcs[callee].c_op != C_OP_CFN { continue }

			arg := hir.extra[hir.b[n].to_int() + 1].to_int()
			if hir.tags[arg] != HK_FN_VALUE or c_entries.contains(
				hir.a[arg]
			) { continue }

			c_entries[hir.a[arg]] = c_base + (c_entry_targets.length().to_uint32() or 0)
			c_entry_targets.append(hir.funcs[hir.a[arg].to_int()].clone())
		} else if hir.tags[n] == HK_INDIRECT_CALL {
			sig := hir_c_fn_sig(hir, hir.tys[hir.a[n].to_int()])
			if sig == 0 or c_calls.contains(
				sig
			) { continue }

			c_calls[sig] = c_sig_types.length().to_uint32() or 0
			c_sig_types.append(sig)
		}
	}

	// A call signature's function follows every entry, so its id is known only now.
	c_calls_base := c_base + (c_entry_targets.length().to_uint32() or 0)
	var c_call_ids = Map[UInt32, UInt32]()
	for sig in c_sig_types {
		c_call_ids[sig] = c_calls_base + c_calls[sig]
	}

	var shared = LowerShared(
		scope_close_local: scope_close_local,
		adapters: adapters,
		unwinding_fns: unwinding_fns,
		scalar_fns: scalar_fns,
		close_fns: close_fns,
		close_ret_tys: close_ret_tys,
		c_errno_fn: c_errno_fn,
		c_last_error_fn: c_last_error_fn,
		c_entries: c_entries,
		c_enter_fn: c_enter_fn,
		c_calls: c_call_ids,
	)
	empty_facts := FnOwnFacts(0, [], [], [])
	var funcs = List[MirFunc]()

	for f in hir.funcs {
		fi := facts_by_fn.get(f.id) or -1
		var closes_arg = List[UnwindClose]()
		fn_closes := closes_of.get(f.id)
		if fn_closes != null { closes_arg = fn_closes.clone() }

		if fi >= 0 {
			shared = lower_one_func(
				hir,
				f,
				own.funcs[fi],
				enable_drops,
				panic_fn,
				closes_arg,
				int_list_ty,
				funcs,
				shared,
			)
		} else {
			shared = lower_one_func(
				hir,
				f,
				empty_facts,
				enable_drops,
				panic_fn,
				closes_arg,
				int_list_ty,
				funcs,
				shared,
			)
		}
	}

	for target in adapted {
		funcs.append(lower_adapter(hir, target))
	}
	for target in c_entry_targets {
		funcs.append(lower_c_entry(hir, target, c_enter_fn))
	}
	for k in 0..c_sig_types.length() {
		funcs.append(lower_c_call_sig(hir, c_sig_types[k], k))
	}
	name_closures(funcs)

	var default_funcs = List[List[UInt32]]()

	for si in 0..hir.structs.length() {
		s := hir.structs[si]
		var ids = List[UInt32]()

		for fi in 0..s.field_types.length() {
			closed := if fi < s.field_defaults.length() { s.field_defaults[fi] } else { HIR_NONE }
			expr := if closed != HIR_NONE {
				closed
			} else if fi < s.field_local_defaults.length() {
				s.field_local_defaults[fi]
			} else {
				HIR_NONE
			}
			var def_set = Set[UInt32]()
			for k in 0..fi {
				def_set.add((k + 1).to_uint32() or 0)
			}

			if expr == HIR_NONE or expr_has_free_local(hir, expr, def_set) {
				ids.append(0)
				continue
			}

			earlier_tys := (0..fi).map(k => s.field_types[k])
			shared = lower_default_func(
				hir,
				f"__default_{si}_{fi}",
				expr,
				s.field_types[fi],
				MIR_TY_STRUCT_BASE + (si.to_uint32() or 0),
				earlier_tys,
				funcs,
				shared,
			)
			ids.append(funcs.length().to_uint32() or 0)
		}

		default_funcs.append(ids)
	}

	var hook_by_name = Map[String, UInt32]()

	for f in hir.funcs {
		is_1 := (
			f.param_types.length() == 1
			and (
				f.name.ends_with("__to_string")
				or f.name.ends_with("__to_json")
				or f.name.ends_with("__hash")
			)
		)
		is_2 := (
			f.param_types.length() == 2
			and f.name.ends_with("__equals")
			and (f.param_modes.length() < 2 or f.param_modes[1] != 1)
			and (f.param_is_var.length() < 2 or not f.param_is_var[1])
		)
		if (
			not f.is_extern
			and (is_1 or is_2)
			and (f.param_modes.is_empty() or f.param_modes[0] != 1)
			and (f.param_is_var.is_empty() or not f.param_is_var[0])
			and not funcs[f.id.to_int()].blocks.is_empty()
		) {
			hook_by_name[f.name.clone()] = f.id
		}
	}

	var json_w_val_by_ty = Map[UInt32, UInt32]()
	var struct_text_hooks = List[UInt32]()
	var struct_json_hooks = List[UInt32]()
	var struct_eq_hooks = List[UInt32]()
	var struct_hash_hooks = List[UInt32]()

	for si in 0..hir.structs.length() {
		s := hir.structs[si]
		sty := MIR_TY_STRUCT_BASE + s.id
		var th UInt32 = 0
		var jh UInt32 = 0
		var eh UInt32 = 0
		var hh UInt32 = 0

		if not s.is_iface {
			tfid := hook_by_name.get(f"{s.name}__to_string")

			if tfid != null and hir.funcs[tfid.to_int()].ret_type == TY_STRING {
				funcs.append(lower_shape_text_hook(sty, tfid))
				th = funcs.length().to_uint32() or 0
			}

			jfid := hook_by_name.get(f"{s.name}__to_json")

			if jfid != null {
				tree_ty := hir.funcs[jfid.to_int()].ret_type

				if is_hir_json_tree(hir, tree_ty) {
					wfid := ensure_json_w_value_extern(funcs, json_w_val_by_ty, tree_ty)
					funcs.append(lower_shape_json_hook(sty, tree_ty, jfid, wfid))
					jh = funcs.length().to_uint32() or 0
				}
			}

			efid := hook_by_name.get(f"{s.name}__equals")

			if (
				efid != null
				and hir.funcs[efid.to_int()].ret_type == TY_BOOL
				and hir.funcs[efid.to_int()].param_types[0] == sty
				and hir.funcs[efid.to_int()].param_types[1] == sty
			) {
				funcs.append(lower_desc_eq_hook(sty, efid))
				eh = funcs.length().to_uint32() or 0
			}

			hfid := hook_by_name.get(f"{s.name}__hash")

			if (
				hfid != null
				and hir.funcs[hfid.to_int()].ret_type == TY_INT
				and hir.funcs[hfid.to_int()].param_types[0] == sty
			) {
				funcs.append(lower_desc_hash_hook(sty, hfid))
				hh = funcs.length().to_uint32() or 0
			}
		}

		struct_text_hooks.append(th)
		struct_json_hooks.append(jh)
		struct_eq_hooks.append(eh)
		struct_hash_hooks.append(hh)
	}

	var enum_text_hooks = List[UInt32]()
	var enum_json_hooks = List[UInt32]()
	var enum_eq_hooks = List[UInt32]()
	var enum_hash_hooks = List[UInt32]()

	for ei in 0..hir.enums.length() {
		en := hir.enums[ei]
		ety := MIR_TY_ENUM_BASE + (ei.to_uint32() or 0)
		var th UInt32 = 0
		var jh UInt32 = 0
		var eh UInt32 = 0
		var hh UInt32 = 0
		tfid := hook_by_name.get(f"{en.name}__to_string")

		if tfid != null and hir.funcs[tfid.to_int()].ret_type == TY_STRING {
			funcs.append(lower_shape_text_hook(ety, tfid))
			th = funcs.length().to_uint32() or 0
		}

		jfid := hook_by_name.get(f"{en.name}__to_json")

		if jfid != null {
			tree_ty := hir.funcs[jfid.to_int()].ret_type

			if is_hir_json_tree(hir, tree_ty) {
				wfid := ensure_json_w_value_extern(funcs, json_w_val_by_ty, tree_ty)
				funcs.append(lower_shape_json_hook(ety, tree_ty, jfid, wfid))
				jh = funcs.length().to_uint32() or 0
			}
		}

		efid := hook_by_name.get(f"{en.name}__equals")

		if (
			efid != null
			and hir.funcs[efid.to_int()].ret_type == TY_BOOL
			and hir.funcs[efid.to_int()].param_types[0] == ety
			and hir.funcs[efid.to_int()].param_types[1] == ety
		) {
			funcs.append(lower_desc_eq_hook(ety, efid))
			eh = funcs.length().to_uint32() or 0
		}

		hfid := hook_by_name.get(f"{en.name}__hash")

		if (
			hfid != null
			and hir.funcs[hfid.to_int()].ret_type == TY_INT
			and hir.funcs[hfid.to_int()].param_types[0] == ety
		) {
			funcs.append(lower_desc_hash_hook(ety, hfid))
			hh = funcs.length().to_uint32() or 0
		}

		enum_text_hooks.append(th)
		enum_json_hooks.append(jh)
		enum_eq_hooks.append(eh)
		enum_hash_hooks.append(hh)
	}

	var structs = List[MirStruct]()

	for s in hir.structs {
		if s.is_c_union {
			var align = 1
			total := c_elem_size_align(hir, MIR_TY_STRUCT_BASE + s.id, align)
			wsize := if align >= 8 { 8 } else if align >= 4 { 4 } else if align >= 2 { 2 } else { 1 }
			wty := if wsize == 8 { TY_UINT64 } else if wsize == 4 { TY_UINT32 } else if wsize == 2 { TY_UINT16 } else { TY_UINT8 }
			nwords := (total + wsize - 1) / wsize
			var wtypes = List[UInt32]()
			var wnames = List[String]()
			var wdefs = List[UInt32]()
			var wclosed = List[Bool]()

			for _w in 0..nwords {
				wtypes.append(wty)
				wnames.append("w")
				wdefs.append(0)
				wclosed.append(false)
			}

			structs.append(
				MirStruct(
					name: s.name.clone(),
					field_types: wtypes,
					field_names: wnames,
					field_default_funcs: wdefs,
					c_struct: true,
					c_union: true,
					field_closed: wclosed,
				)
			)
			continue
		}

		structs.append(
			MirStruct(
				name: s.name.clone(),
				field_types: s.field_types.clone(),
				field_names: s.field_names.clone(),
				field_default_funcs: default_funcs[
					s.id.to_int()
				].clone(),
				is_iface: s.is_iface,
				iface_methods: s.iface_methods.clone(),
				is_word: s.is_word,
				is_foreign: s.is_foreign,
				c_struct: s.is_c_struct,
				c_packed: s.is_c_packed,
				field_is_ptr: s.field_is_ptr.clone(),
				field_looks: s.field_borrows.clone(),
				close_fn: struct_close_fn_name(
					hir,
					s.id.to_int(),
					shared.close_fns,
				),
				close_moves_self: struct_close_moves_self(
					hir,
					s.id.to_int(),
					shared.close_fns,
				),
				field_closed: s.field_types.map(
					ft => type_has_close(
						hir,
						shared.close_fns,
						ft,
						0,
					)
				),
				text_hook_fn: struct_text_hooks[s.id.to_int()],
				json_hook_fn: struct_json_hooks[s.id.to_int()],
				eq_hook_fn: struct_eq_hooks[s.id.to_int()],
				hash_hook_fn: struct_hash_hooks[s.id.to_int()],
			)
		)
	}

	var enums = List[MirEnum]()

	for ei in 0..hir.enums.length() {
		e := hir.enums[ei]
		enums.append(
			MirEnum(
				name: e.name.clone(),
				flat_field_types: e.flat_field_types.clone(),
				case_flat_offsets: e.case_flat_offsets.clone(),
				case_names: e.case_names.clone(),
				flat_field_names: e.flat_field_names.clone(),
				text_hook_fn: enum_text_hooks[ei],
				json_hook_fn: enum_json_hooks[ei],
				eq_hook_fn: enum_eq_hooks[ei],
				hash_hook_fn: enum_hash_hooks[ei],
			)
		)
	}

	var uses_rt = not hir.source_files.is_empty()
	for f in funcs {
		if (func_uses_runtime(f) or (f.name == "main" and mir_is_result(f.ret_type))) {
			uses_rt = true
		}
	}

	fn_arg_is_word := hir.fn_sig_params.map(
		ps => {
			if ps.is_empty() { return false } p0 := ps[0]
			if not is_struct_ty(p0) { return false } si := struct_idx(p0)
			return si < structs.length() and structs[si].is_word
		}
	)

	fn_param_counts := hir.fn_sig_params.map(ps => ps.length())
	var module = MirModule(
		funcs: funcs,
		structs: structs,
		uses_runtime: uses_rt,
		enums: enums,
		list_elems: list_elems,
		map_keys: hir.map_keys.clone(),
		map_vals: hir.map_vals.clone(),
		promise_inners: hir.promise_inners.clone(),
		result_oks: hir.result_oks.clone(),
		result_errs: hir.result_errs.clone(),
		error_struct_ty: hir.error_struct_ty,
		native_failure_ty: hir.native_failure_ty,
		described_natives: described_natives(),
		source_files: hir.source_files.clone(),
		source_line_starts: hir.source_line_starts.clone(),
		parks: own.parks.clone(),
		fn_arg_is_word: fn_arg_is_word,
		fn_param_counts: fn_param_counts,
	)
	boxed := boxed_enums(module)
	for i in 0..boxed.length() {
		module.enums[i].boxed = boxed[i]
	}
	module.boxed_opts = boxed_opts(module)
	mark_owners(module)
	synthesize_drop_glue(module)
	return module
}

fn struct_close_fn_name(hir HirModule, sid Int, close_fns Map[UInt32, UInt32]) String {
	ty := MIR_TY_STRUCT_BASE + (sid.to_uint32() or 0)
	cfid := close_fns.get(ty)
	if cfid != null { return hir.funcs[cfid.to_int()].name.clone() }

	cname := f"__struct_close_{sid}"
	for f in hir.funcs {
		if f.name == cname { return cname }
	}
	return ""
}

fn struct_close_moves_self(hir HirModule, sid Int, close_fns Map[UInt32, UInt32]) Bool {
	ty := MIR_TY_STRUCT_BASE + (sid.to_uint32() or 0)
	cfid := close_fns.get(ty)
	if cfid == null { return false }

	cf := hir.funcs[cfid.to_int()]
	if not cf.param_is_var.is_empty() and cf.param_is_var[0] { return false }

	return not cf.param_modes.is_empty() and cf.param_modes[0] == 1
}

fn hir_type_fully_moved_by_close(
	hir HirModule,
	close_fns Map[UInt32, UInt32],
	ty UInt32,
	depth Int,
) Bool {
	if depth >= 8 { return false }

	if is_struct_ty(ty) {
		sid := struct_idx(ty)
		return (
			sid < hir.structs.length()
			and struct_close_moves_self(hir, sid, close_fns)
		)
	}

	if is_nullable_ty(ty) {
		return hir_type_fully_moved_by_close(
			hir,
			close_fns,
			nullable_inner(ty),
			depth + 1,
		)
	}

	return false
}

fn hir_type_has_move_close(
	hir HirModule,
	close_fns Map[UInt32, UInt32],
	ty UInt32,
	depth Int,
) Bool {
	if depth >= 8 { return false }

	if is_struct_ty(ty) {
		sid := struct_idx(ty)
		if sid >= hir.structs.length() { return false }
		if struct_close_moves_self(hir, sid, close_fns) { return true }

		s := hir.structs[sid]
		if s.is_iface { return false }

		for fi in 0..s.field_types.length() {
			if fi < s.field_is_ptr.length() and s.field_is_ptr[fi] { continue }
			if fi < s.field_borrows.length() and s.field_borrows[fi] { continue }
			if hir_type_has_move_close(hir, close_fns, s.field_types[fi], depth + 1) {
				return true
			}
		}

		return false
	}

	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		if ei >= hir.enums.length() { return false }

		for ft in hir.enums[ei].flat_field_types {
			if hir_type_has_move_close(hir, close_fns, ft, depth + 1) { return true }
		}
		return false
	}

	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		li := (ty - MIR_TY_LIST_BASE).to_int()
		return (
			li < hir.list_elems.length()
			and hir_type_has_move_close(
				hir,
				close_fns,
				hir.list_elems[li],
				depth + 1,
			)
		)
	}

	if is_nullable_ty(ty) {
		return hir_type_has_move_close(hir, close_fns, nullable_inner(ty), depth + 1)
	}

	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_RESULT_BASE {
		mi := (ty - MIR_TY_MAP_BASE).to_int()
		return (
			mi < hir.map_vals.length()
			and hir_type_has_move_close(
				hir,
				close_fns,
				hir.map_vals[mi],
				depth + 1,
			)
		)
	}

	if mir_is_result(ty) {
		ri := (ty - MIR_TY_RESULT_BASE).to_int()
		return (
			ri < hir.result_oks.length()
			and hir_type_has_move_close(
				hir,
				close_fns,
				hir.result_oks[ri],
				depth + 1,
			)
		)
	}

	return false
}

fn find_list_ty(hir HirModule, et UInt32) UInt32 {
	for i in 0..hir.list_elems.length() {
		if hir.list_elems[i] == et {
			return MIR_TY_LIST_BASE + (i.to_uint32() or 0)
		}
	}
	return TY_VOID
}

fn type_has_close(
	hir HirModule,
	close_fns Map[UInt32, UInt32],
	ty UInt32,
	depth Int,
) Bool {
	if depth >= 8 { return false }
	if close_fns.contains(
		ty
	) { return true }

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		if si >= hir.structs.length() { return false }

		s := hir.structs[si]
		if s.is_iface { return false }

		for fi in 0..s.field_types.length() {
			if fi < s.field_is_ptr.length() and s.field_is_ptr[fi] { continue }
			if fi < s.field_borrows.length() and s.field_borrows[fi] { continue }
			if type_has_close(hir, close_fns, s.field_types[fi], depth + 1) { return true }
		}

		return false
	}

	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		if ei >= hir.enums.length() { return false }

		for ft in hir.enums[ei].flat_field_types {
			if type_has_close(hir, close_fns, ft, depth + 1) { return true }
		}
		return false
	}

	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		li := (ty - MIR_TY_LIST_BASE).to_int()
		return (
			li < hir.list_elems.length()
			and type_has_close(
				hir,
				close_fns,
				hir.list_elems[li],
				depth + 1,
			)
		)
	}

	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_PROMISE_BASE {
		mi := (ty - MIR_TY_MAP_BASE).to_int()
		return (
			mi < hir.map_vals.length()
			and type_has_close(hir, close_fns, hir.map_vals[mi], depth + 1)
		)
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		return type_has_close(hir, close_fns, ty - MIR_TY_NULLABLE_BASE, depth + 1)
	}

	if ty >= MIR_TY_RESULT_BASE {
		ri := (ty - MIR_TY_RESULT_BASE).to_int()
		if ri >= hir.result_oks.length() { return false }

		return (
			type_has_close(hir, close_fns, hir.result_oks[ri], depth + 1)
			or type_has_close(
				hir,
				close_fns,
				hir.result_errs[ri],
				depth + 1,
			)
		)
	}

	return false
}
