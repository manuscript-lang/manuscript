// Packed SoA Typed HIR + immutable ModuleSummary (purity & exports) for incremental
// checking, lowering, and future Z3/SMT formal verification.
import Diagnostic, Span, StringTable, span_none, string_table_new from "@syntax/span.ms"

export HIR_NONE UInt32 := 0
// Purity lattice (verification-ready)
export PURITY_TOTAL UInt8 := 0  // no effects, no faults
export PURITY_PARTIAL UInt8 := 1  // no I/O effects, may fault (e.g., checked arithmetic)
export PURITY_EFFECTFUL UInt8 := 2  // reaches I/O or host effects
// HIR node tags (explicit, total operations)
export HK_BLOCK UInt8 := 1  // a=extra_idx, b=stmt_count
export HK_RETURN UInt8 := 2  // a=expr (or 0), b=0
export HK_LOCAL_DEF UInt8 := 3  // a=local_id, b=init_expr
export HK_LOCAL_SET UInt8 := 4  // a=local_id, b=rhs_expr
export HK_WHILE UInt8 := 5  // a=cond_expr, b=body_block
export HK_EXPR_STMT UInt8 := 6  // a=expr, b=0
export HK_BREAK UInt8 := 7  // a=0, b=0
export HK_CONTINUE UInt8 := 8  // a=0, b=0
export HK_FOR_RANGE UInt8 := 9  // a=var_local_id, b=extra_idx -> [start_expr, end_expr, body_block]
export HK_INT_LIT UInt8 := 20  // a=ints_idx, b=0
export HK_BOOL_LIT UInt8 := 21  // a=0|1, b=0
export HK_STR_LIT UInt8 := 22  // a=str_id, b=0
export HK_LOCAL_GET UInt8 := 23  // a=local_id, b=0
export HK_NEG_CHECKED UInt8 := 24  // a=operand, b=0
export HK_NOT UInt8 := 25  // a=operand, b=0
export HK_ADD_CHECKED UInt8 := 26  // a=lhs, b=rhs
export HK_SUB_CHECKED UInt8 := 27  // a=lhs, b=rhs
export HK_MUL_CHECKED UInt8 := 28  // a=lhs, b=rhs
export HK_DIV_CHECKED UInt8 := 29  // a=lhs, b=rhs
export HK_MOD_CHECKED UInt8 := 30  // a=lhs, b=rhs
export HK_CMP_EQ UInt8 := 31  // a=lhs, b=rhs
export HK_CMP_NE UInt8 := 32  // a=lhs, b=rhs
export HK_CMP_LT UInt8 := 33  // a=lhs, b=rhs
export HK_CMP_LE UInt8 := 34  // a=lhs, b=rhs
export HK_CMP_GT UInt8 := 35  // a=lhs, b=rhs
export HK_CMP_GE UInt8 := 36  // a=lhs, b=rhs
export HK_AND UInt8 := 37  // a=lhs, b=rhs
export HK_OR UInt8 := 38  // a=lhs, b=rhs
export HK_CALL UInt8 := 39  // a=callee_fn_id, b=extra_idx -> [arg_count, arg0, ...]
export HK_IF UInt8 := 40  // a=cond, b=extra_idx -> [then_node, else_node]
export HK_PRINT UInt8 := 41  // a=arg_expr, b=0
export HK_STRUCT_INIT UInt8 := 42  // a=struct_idx, b=extra_idx -> [argc, arg0, ...]
export HK_FIELD_GET UInt8 := 43  // a=target_expr, b=field_idx
export HK_FIELD_SET UInt8 := 44  // a=local_id, b=extra_idx -> [field_idx, rhs_expr]
export HK_LOCAL_ADDR UInt8 := 45  // a=local_id, b=0 (ptr to local for var param)
export HK_CAST UInt8 := 46  // a=operand, b=0 (ty=target scalar type)
export HK_NULL UInt8 := 47  // a=0, b=0 (ty=T?)
export HK_NULLABLE_WRAP UInt8 := 48  // a=inner_expr, b=0 (ty=T?)
export HK_IS_NOT_NULL UInt8 := 49  // a=nullable_expr, b=0 (ty=TY_BOOL)
export HK_NULLABLE_UNWRAP UInt8 := 50  // a=nullable_expr, b=0 (ty=T)
export HK_NULLABLE_OR UInt8 := 51  // a=nullable_expr, b=fallback_expr (ty=T)
export HK_ENUM_INIT UInt8 := 52  // a=enum_idx, b=extra_idx -> [tag_idx, argc, arg0, ...]
export HK_ENUM_TAG UInt8 := 53  // a=enum_expr, b=0 (ty=TY_INT32)
export HK_ENUM_FIELD UInt8 := 54  // a=enum_expr, b=flat_idx
export HK_RES_OK UInt8 := 55  // a=val_expr (or 0), b=0 (ty=T!)
export HK_RES_ERR UInt8 := 56  // a=err_expr, b=0 (ty=T!)
export HK_RES_IS_OK UInt8 := 57  // a=res_expr, b=0 (ty=TY_BOOL)
export HK_RES_UNWRAP_OK UInt8 := 58  // a=res_expr, b=0 (ty=T)
export HK_RES_UNWRAP_ERR UInt8 := 59  // a=res_expr, b=0 (ty=TY_STRING)
export HK_TRY UInt8 := 60  // a=res_expr, b=0 (ty=T)
export HK_MATCH UInt8 := 61  // a=scrutinee, b=extra_idx -> [arms, (pkind, pval, bc, (lid, fidx)..., body)...]
export HK_STR_CONCAT UInt8 := 62  // a=lhs, b=rhs
export HK_STR_EQ UInt8 := 63  // a=lhs, b=rhs (ty=TY_BOOL)
export HK_STR_LEN UInt8 := 64  // a=str_expr, b=0 (ty=TY_INT)
export HK_STR_IS_EMPTY UInt8 := 65  // a=str_expr, b=0 (ty=TY_BOOL)
export HK_STR_CLONE UInt8 := 66  // a=str_expr, b=0 (ty=TY_STRING)
export HK_STR_CONTAINS UInt8 := 67  // a=haystack, b=needle (ty=TY_BOOL)
export HK_STR_STARTS_WITH UInt8 := 68  // a=str, b=prefix (ty=TY_BOOL)
export HK_STR_ENDS_WITH UInt8 := 69  // a=str, b=suffix (ty=TY_BOOL)
export HK_STR_VIEW UInt8 := 135  // a=str, b=extra_idx -> [start, end] (ty=TY_STRING): a borrowed part of the text, nothing copied
export HK_STR_SLICE UInt8 := 70  // a=str, b=extra_idx -> [start, end] (ty=TY_STRING)
export HK_INT_TO_STR UInt8 := 71  // a=int_expr, b=0 (ty=TY_STRING)
export HK_LIST_NEW UInt8 := 72  // a=0, b=0 (ty=List[T])
export HK_LIST_LIT UInt8 := 73  // a=extra_idx -> [count, e0, ...], b=0 (ty=List[T])
export HK_LIST_APPEND UInt8 := 74  // a=local_id, b=val_expr (ty=TY_VOID)
export HK_LIST_LEN UInt8 := 75  // a=list_expr, b=0 (ty=TY_INT)
export HK_LIST_GET UInt8 := 76  // a=list_expr, b=idx_expr (ty=T)
export HK_LIST_SET UInt8 := 77  // a=local_id, b=extra_idx -> [idx_expr, val_expr] (ty=TY_VOID)
export HK_LIST_CLEAR UInt8 := 78  // a=local_id, b=0 (ty=TY_VOID)
export HK_LIST_POP UInt8 := 79  // a=local_id, b=0 (ty=T?)
export HK_FOR_LIST UInt8 := 80  // a=var_local_id, b=extra_idx -> [list_expr, body_block]
export HK_STR_VIEW_BYTES UInt8 := 81  // a=str_expr, b=0 (ty=TY_BYTES)
export HK_LIST_JOIN UInt8 := 82  // a=list_expr, b=sep_expr (ty=TY_STRING)
export HK_VALUE_CLONE UInt8 := 136  // a=value_expr, b=0 (ty=the value's): a deep copy of a value the owner keeps
export HK_LIST_CLONE UInt8 := 83  // a=list_expr, b=0 (ty=List[T])
export HK_LIST_EXTEND UInt8 := 84  // a=local_id, b=other_list_expr (ty=TY_VOID)
export HK_MAP_NEW UInt8 := 85  // a=0, b=0 (ty=Map[K, V])
export HK_MAP_SET UInt8 := 86  // a=local_id, b=extra_idx -> [key_expr, val_expr] (ty=TY_VOID)
export HK_MAP_GET UInt8 := 87  // a=map_expr, b=key_expr (ty=V?)
export HK_MAP_CONTAINS UInt8 := 88  // a=map_expr, b=key_expr (ty=TY_BOOL)
export HK_MAP_LEN UInt8 := 89  // a=map_expr, b=0 (ty=TY_INT)
export HK_MAP_CLEAR UInt8 := 90  // a=local_id, b=0 (ty=TY_VOID)
export HK_MAP_CLONE UInt8 := 91  // a=map_expr, b=0 (ty=Map[K, V])
export HK_MAP_KEYS UInt8 := 92  // a=map_expr, b=0 (ty=List[K])
export HK_MAP_VALUES UInt8 := 93  // a=map_expr, b=0 (ty=List[V])
export HK_LIST_MAP UInt8 := 94  // a=item_local_id, b=extra_idx -> [list_expr, body_expr] (ty=List[R])
export HK_LIST_FILTER UInt8 := 95  // a=item_local_id, b=extra_idx -> [list_expr, pred_expr] (ty=List[T])
export HK_RANGE_MAP UInt8 := 96  // a=item_local_id, b=extra_idx -> [start_expr, end_expr, body_expr] (ty=List[R])
export HK_STR_SPLIT UInt8 := 97  // a=str_expr, b=sep_expr (ty=List[String])
export HK_STR_REPLACE UInt8 := 98  // a=str_expr, b=extra_idx -> [old_expr, new_expr] (ty=TY_STRING)
export HK_STR_TRIM UInt8 := 99  // a=str_expr, b=0 (ty=TY_STRING)
export HK_INT_TO_U32 UInt8 := 100  // a=int_expr, b=0 (ty=UInt32?)
export HK_FIELD_ADDR UInt8 := 101  // a=base_ptr_expr, b=field_idx (ty=field_ty)
export HK_LIST_ELEM_ADDR UInt8 := 102  // a=list_ptr_expr, b=idx_expr (ty=elem_ty)
export HK_PTR_STORE UInt8 := 103  // a=ptr_expr, b=val_expr (ty=TY_VOID)
export HK_MAP_REMOVE UInt8 := 104  // a=map_ptr_expr, b=key_expr (ty=TY_VOID)
export HK_MAP_ENTRIES UInt8 := 105  // a=map_expr, b=entry_struct_id (ty=List[MapEntry])
export HK_BYTES_DECODE_UTF8 UInt8 := 106  // a=bytes_expr, b=0 (ty=String!)
export HK_STR_FIND_CHAR UInt8 := 107  // a=item_local_id, b=extra_idx -> [str_expr, pred_expr] (ty=Int?)
export HK_LIST_GET_OPT UInt8 := 108  // a=list_expr, b=idx_expr (ty=T?)
export HK_STR_PARSE_INT UInt8 := 109  // a=str_expr, b=0 (ty=Int?)
export HK_PROMISE_WAIT UInt8 := 110  // a=promise_expr, b=0 (ty=T!)
export HK_BYTES_INDEX_OF_BYTE UInt8 := 111  // a=bytes_expr, b=extra_idx -> [byte_expr, start_expr] (ty=Int?)
export HK_BYTES_VIEW UInt8 := 112  // a=bytes_expr, b=extra_idx -> [start_expr, end_expr] (ty=TY_BYTES)
export HK_STR_SCALAR_AT UInt8 := 113  // a=str_expr, b=extra_idx -> [off_expr, def_expr or HIR_NONE] (ty=TY_INT)
export HK_STR_LINES UInt8 := 114  // a=str_expr, b=0 (ty=List[String])
export HK_OK_OR UInt8 := 115  // a=opt_expr, b=err_expr (ty=T!)
export HK_STR_LAST_INDEX_OF UInt8 := 116  // a=str_expr, b=needle_expr (ty=Int?)
export HK_STR_REPEAT UInt8 := 117  // a=str_expr, b=count_expr (ty=TY_STRING)
export HK_LIST_SORT UInt8 := 118  // a=list_ptr_expr, b=0 (ty=TY_VOID)
export HK_STR_SCALAR_LEN UInt8 := 119  // a=str_expr, b=0 (ty=TY_INT)
export HK_STR_INDEX_OF UInt8 := 120  // a=str_expr, b=needle_expr (ty=Int?)
export HK_STR_LOWER UInt8 := 121  // a=str_expr, b=0 (ty=TY_STRING)
export HK_LIST_REMOVE UInt8 := 122  // a=list_ptr_expr, b=idx_expr (ty=TY_VOID)
export HK_LIST_REPEAT UInt8 := 123  // a=list_expr, b=count_expr (ty=List[T])
export HK_IFACE_BOX UInt8 := 124  // a=val_expr, b=iface_struct_id (ty=TY_STRUCT_BASE+iface_struct_id)
export HK_IFACE_CALL UInt8 := 125  // a=iface_expr, b=extra_idx -> [method_idx, fn_id, argc, arg0..argN]
export HK_FLOAT_LIT UInt8 := 126  // a=str_id, b=0 (ty=TY_FLOAT64|TY_FLOAT32)
export HK_FLOAT_TO_STR UInt8 := 127  // a=float_expr, b=0 (ty=TY_STRING)
export HK_CLOSURE UInt8 := 128  // a=lifted_fn_id, b=env_expr_or_none (ty=TY_FN_BASE+idx)
export HK_INDIRECT_CALL UInt8 := 129  // a=callee_expr (a function value, or a `CFn` pointer called through the C ABI), b=extra_idx -> [argc, arg0..argN] (ty=ret_ty)
export HK_FN_VALUE UInt8 := 131  // a=target_fn_id, b=0: a plain function used as a value (ty=TY_FN_BASE+idx)
export HK_MAP_UPDATE UInt8 := 132  // a=map_ptr_expr, b=extra_idx -> [key_expr, initial_expr, change_fn_expr] (ty=TY_VOID)
export HK_STR_SCALAR_TEXT UInt8 := 134  // a=str, b=byte_offset (ty=TY_STRING): the scalar that starts at the offset, as a string
export HK_LIST_SORT_CMP UInt8 := 133  // a=list_ptr_expr, b=compare_fn_expr (ty=TY_VOID): sorts in place, stable, by `compare(a, b)`
export HK_LIST_INSERT UInt8 := 130  // a=list_ptr_expr, b=extra_idx -> [idx_expr, val_expr] (ty=TY_VOID)
export HK_MAP_ELEM_ADDR UInt8 := 137  // a=map_ptr_expr, b=key_expr (ty=val_ty)
export HK_INLINE_SCOPE UInt8 := 138  // a=inline_scope_idx, b=inner_expr (ty=inner_expr's ty)
export HK_LIST_SPLICE UInt8 := 139  // a=list_ptr_expr, b=extra_idx -> [start_expr, count_expr, repl_expr] (ty=TY_VOID)
export HK_IFACE_TO_STRING UInt8 := 142  // a=iface_expr, b=iface_struct_id (ty=TY_STRING)
// The end of an `if var v = place[key]? {..}` body: `v` goes back into its own entry.
// a=elem_addr_expr, b=local_get of `v` (ty=TY_VOID)
export HK_WRITEBACK UInt8 := 143
// Match pattern kinds
export PAT_WILD UInt32 := 0
export PAT_INT UInt32 := 1
export PAT_BOOL UInt32 := 2
export PAT_NULL UInt32 := 3
export PAT_ENUM UInt32 := 4
export PAT_OK UInt32 := 5
export PAT_ERR UInt32 := 6
export PAT_STR UInt32 := 7
export PAT_IFACE UInt32 := 8

export type HirStruct {
	id UInt32
	name String
	field_names List[String]
	field_types List[UInt32]
	field_defaults List[UInt32] = []
	// Defaults that read earlier fields (local 0 is the record, fields follow). Callers
	// rebuild these from the declaration; only the shape's default hooks use them.
	field_local_defaults List[UInt32] = []
	// Fields declared with a `&` type: they look at a value instead of owning one.
	field_borrows List[Bool] = []
	// Fields stored as a pointer to a caller slot (closure env var captures).
	field_is_ptr List[Bool] = []
	is_iface Bool = false
	// Stands for a type parameter that has no bound, so it has no operations.
	unbounded Bool = false
	// Marked `// ms: data` in the standard library: a plain value that copies instead
	// of moving.
	is_data Bool = false
	// A runtime object the program holds as one word it passes to the runtime as is
	// (BigInt).
	is_word, is_opaque Bool = false
	// An `extern type` the program declares, or a `Ptr[T]` of @std/c.ms: a C pointer
	// C owns, never dropped by Manuscript.
	is_foreign Bool = false
	// A `Ptr[T]` of @std/c.ms: an address, which copies like a number.
	is_c_ptr Bool = false
	// `CMemory[T]` of @std/c.ms: a C buffer whose bodiless operations are the compiler's.
	is_c_memory Bool = false
	// `CFn[F]` of @std/c.ms: a C function pointer, called through the C ABI.
	is_c_fn Bool = false
	// An `extern type` with fields: a C struct, laid out as C lays out its fields, that
	// crosses an `extern fn` by value.
	is_c_struct, is_c_packed, is_c_union Bool = false
	// Fixed-size C inline array `[N]T` (`c_array_len > 0`).
	c_array_len, c_array_elem UInt32 = 0
	iface_methods List[UInt32] = []
	// For a monomorphized generic struct instance: the base template struct id
	// (null when not an instance) and its concrete type arguments.
	generic_base UInt32? = null
	type_args List[UInt32] = []
}

export type HirEnum {
	id UInt32
	name String
	case_names List[String]
	case_field_types List[List[UInt32]]
	flat_field_types List[UInt32]
	case_flat_offsets List[UInt32]
	// The name of each payload field in `flat_field_types` order, for shape tables.
	flat_field_names List[String] = []
	// Marked `// ms: data` in the standard library: copies instead of moving.
	is_data, is_opaque Bool = false
	// An instance of a generic enum names the declaration and the arguments it applies.
	generic_base UInt32? = null
	type_args List[UInt32] = []
}

export type FnSummary {
	name String
	param_types List[UInt32]
	ret_type UInt32
	purity UInt8
}

export type ModuleSummary {
	exports List[FnSummary]
}

// The statement that closes `local` of function `func`.
export type UnwindClose {
	func, local, stmt UInt32
}

export type HirFunc {
	id UInt32
	name String
	exported, is_extern Bool
	purity UInt8
	param_names List[String]
	param_types List[UInt32]
	ret_type UInt32
	local_names List[String]
	local_types List[UInt32]
	local_mut List[Bool]
	body UInt32
	span Span
	param_is_var List[Bool] = []
	// What a fault trace calls this function when its name is made up: `test adds`,
	// `bench sort`. Empty means the name.
	display String = ""
	// How each parameter takes its argument: 0 borrow, 1 `move`, 2 `hold`; empty means
	// all borrow.
	param_modes List[UInt32] = []
	// The result type is written with `&`.
	ret_borrow Bool = false
	param_defaults List[UInt32] = []
	// A method written `fn move Type.name()`: it takes its receiver and ends it.
	recv_move Bool = false
	// The one check of a type-set method against its abstract `Self`, kept for its
	// diagnostics: each member has its own copy, which is the one that is compiled.
	abstract_self Bool = false
	// Locals backed by a borrowed pointer slot (non-escaping closure var captures).
	local_is_ptr List[Bool] = []
	// Locals the compiler made for itself (a scrutinee, a loop counter, a return slot):
	// no name in the program refers to them. Empty means none.
	local_temp List[Bool] = []
	// Explicit binding spans for locals whose HIR def node is a parent construct (e.g.
	// match pattern bindings).
	local_spans Map[UInt32, Span] = Map[UInt32, Span]()
	// An extern: the `// ms: words NUMBER TEXT` header lines of the file that declares
	// it, one per line, which word a failed status differently from the usual.
	status_words String = ""
	// An extern that returns `T!`: the type the runtime call itself answers,
	// `Result[T, NativeFailure]`. Lowering turns the failure into the `Error` of `ret_type`.
	raw_ret_type UInt32 = 0
	// What the extern's failures name as their subject (`filesystem`).
	status_domain String = "runtime"
	// The checker made this function for a runtime call (`msrt_panic`): no source
	// declares it, and its span is the first call site. Tooling that lists declarations
	// skips it.
	synthetic, is_stdlib Bool = false
	// A call never returns (the runtime's panic): control does not continue after it.
	diverges Bool = false
	// A bodiless operation of @std/c.ms (`c_ops.ms`): lowering writes each call as
	// instructions. `C_OP_NONE` (0) for every other function.
	c_op UInt8 = 0
	// Bound type argument `T` for `@std/c.ms` operations with no value parameter
	// (`c_size[T]()`, `c_align[T]()`).
	c_type_arg UInt32 = 0
	// True for `extern fn` declarations that use the platform C ABI (user externs
	// and `@std/c.ms` externs like `calloc`/`free`).
	is_c_abi Bool = false
	// A C variadic `extern fn f(a CInt, ...)`. Each call is typed as an instance of it
	// (`variadic_fixed` >= 0) whose parameters are the declared ones then one per extra
	// argument; every instance links to the same C symbol.
	is_variadic Bool = false
	variadic_fixed Int = -1
	// By parameter: true when the generic template's declared type mentions a type
	// parameter.
	param_has_typevar List[Bool] = []
	// True for abstract generic specializations retained for ownership checking.
	is_abstract Bool = false
	// The nodes made while its body was checked, `nodes_from` up to `nodes_to` (not
	// included): its statements and the closes that end its scopes.
	nodes_from, nodes_to UInt32 = 0
}

// The checked type of a module-level constant or of a type alias's target, by the
// module's file index and the name.
export type HirDeclType {
	file UInt32
	name String
	ty UInt32
}

export type HirModule {
	tags List[UInt8]
	tys List[UInt32]
	a List[UInt32]
	b List[UInt32]
	extra List[UInt32]
	spans List[Span]
	ints List[Int]
	strings StringTable
	structs List[HirStruct]
	funcs List[HirFunc]
	summary ModuleSummary
	diags List[Diagnostic]
	enums List[HirEnum] = []
	list_elems List[UInt32] = []
	map_keys List[UInt32] = []
	map_vals List[UInt32] = []
	promise_inners List[UInt32] = []
	result_oks List[UInt32] = []
	result_errs List[UInt32] = []
	error_struct_ty UInt32 = 0
	// The record a failed native answers: its status number and the text it said. Zero
	// until a call needs it.
	native_failure_ty UInt32 = 0
	// The function that builds an `Error` from a failed native's status; `-1` when
	// none.
	status_error_fn Int = -1
	fn_sig_params List[List[UInt32]] = []
	fn_sig_param_vars List[List[Bool]] = []
	fn_sig_param_modes List[List[UInt32]] = []
	fn_sig_rets List[UInt32] = []
	fn_sig_ret_borrows List[Bool] = []
	// Operand nodes that an explicit `.clone()` returns unchanged: reading them copies
	// the value instead of moving it.
	cloned_nodes List[UInt32] = []
	// The statements that close a resource local when its scope ends; the ownership
	// pass skips one whose local was already moved.
	scope_closes List[UInt32] = []
	// The local each of those statements closes, in the same order.
	scope_close_locals List[UInt32] = []
	// The statement that closes a resource local of a function, as at the end of its
	// scope but outside the function's body: a cancelled task runs it where it leaves
	// the function, if the local is live there.
	unwind_closes List[UnwindClose] = []
	// Synthetic locals created inside scope/unwind close statements (which `flow`
	// skips) that must be dropped when their owning block finishes: block -> locals.
	close_drops Map[UInt32, List[UInt32]] = Map[UInt32, List[UInt32]]()
	// Synthetic call nodes inside scope/unwind close statements whose discarded
	// return value (e.g. `Void!Error`) must be dropped.
	close_temps Set[UInt32] = Set[UInt32]()
	// Synthetic close statements for discarded resource expressions; MIR shields
	// them from task cancellation just like scope-end closes.
	discard_closes Set[UInt32] = Set[UInt32]()
	// Internal HK_LIST_SET nodes (replace/swap/reverse/insert/sort) that move slots
	// without owning/dropping the overwritten element.
	raw_list_sets Set[UInt32] = Set[UInt32]()
	// Internal HK_LIST_GET nodes paired with raw_list_sets that move slots out
	// without copying the element.
	raw_list_gets Set[UInt32] = Set[UInt32]()
	source_files List[String] = []
	source_line_starts List[List[UInt32]] = []
	// The `file::name` of each test of a test build, by test index.
	test_names List[String] = []
	// The standard operation a node performs when the checker resolved a call to a
	// built-in method: the receiver's type and the method, as `String.clone`, by node.
	operations Map[UInt32, String] = Map[UInt32, String]()
	// The type of each constant a project module declares, written or taken from its
	// value.
	const_types List[HirDeclType] = []
	// The target of each alias without parameters a project module declares.
	alias_types List[HirDeclType] = []
	// Inline fault-trace scopes (default arguments and inlined stdlib methods).
	inline_scopes List[HirInlineScope] = []
	// The functions an interface box (`HK_IFACE_BOX`) makes callable through the
	// interface, by the box node: the boxed type's methods.
	iface_box_methods Map[UInt32, List[UInt32]] = Map[UInt32, List[UInt32]]()
	// The first node of the nodes that make up a parameter default's value, by the id
	// of the value's last node: the calls a call site that omits the argument makes.
	default_first Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	// Checked HIR node id per AST node id for each user module (empty for stdlib).
	ast_nodes List[List[UInt32]] = []
	// Declared HIR function id per AST NK_FN_DECL node id for each module.
	ast_decls List[Map[UInt32, UInt32]] = []
}

// One inlined callee scope recorded in HIR (`HK_INLINE_SCOPE`).
export type HirInlineScope {
	name String
	file UInt32
	call Span
}

export fn hir_module_new() HirModule {
	var m = HirModule(
		[], [], [], [], [], [], [], string_table_new(), [], [], ModuleSummary([]), []
	)
	m.tags.append(0)
	m.tys.append(0)
	m.a.append(0)
	m.b.append(0)
	m.spans.append(span_none())
	return m
}

fn var HirModule.add_node(tag UInt8, ty, a, b UInt32, span Span) UInt32 {
	id := self.tags.length().to_uint32() or 0
	self.tags.append(tag)
	self.tys.append(ty)
	self.a.append(a)
	self.b.append(b)
	self.spans.append(span)
	return id
}

fn var HirModule.add_int(value Int) UInt32 {
	id := self.ints.length().to_uint32() or 0
	self.ints.append(value)
	return id
}

fn var HirModule.push_extra(val UInt32) UInt32 {
	idx := self.extra.length().to_uint32() or 0
	self.extra.append(val)
	return idx
}

fn HirModule.tag(id UInt32) UInt8 => self.tags[id.to_int()]

fn HirModule.ty(id UInt32) UInt32 => self.tys[id.to_int()]

fn HirModule.lhs(id UInt32) UInt32 => self.a[id.to_int()]

fn HirModule.rhs(id UInt32) UInt32 => self.b[id.to_int()]

fn hold HirModule.span(id UInt32) &Span => self.spans[id.to_int()]

fn var HirModule.record_ast_node(file, ast_node, hir_node UInt32) Void {
	fi := file.to_int()
	ni := ast_node.to_int()
	if (
		fi >= 0 and fi < self.ast_nodes.length().to_int_wrapping() and ni >= 0
		and ni < self.ast_nodes[fi].length().to_int_wrapping()
	) {
		self.ast_nodes[fi][ni.to_uint64_wrapping()] = hir_node
	}
}

fn var HirModule.record_ast_decl(file, ast_decl, fn_id UInt32) Void {
	fi := file.to_int()
	if fi >= 0 and fi < self.ast_decls.length().to_int_wrapping() {
		self.ast_decls[fi][ast_decl] = fn_id
	}
}

fn HirModule.node_for_ast(file, ast_node UInt32) UInt32 {
	fi := file.to_int()
	ni := ast_node.to_int()
	if (
		fi < 0 or fi >= self.ast_nodes.length().to_int_wrapping() or ni < 0
		or ni >= self.ast_nodes[fi].length().to_int_wrapping()
	) {
		return HIR_NONE
	}

	return self.ast_nodes[fi][ni]
}

fn HirModule.type_of_ast(file, ast_node UInt32) UInt32 {
	hid := self.node_for_ast(file, ast_node)
	if hid == HIR_NONE { return 0 }

	return self.tys[hid.to_int()]
}

fn HirModule.tag_of_ast(file, ast_node UInt32) UInt8 {
	hid := self.node_for_ast(file, ast_node)
	if hid == HIR_NONE { return 0 }

	return self.tags[hid.to_int()]
}

fn HirModule.callee_of_ast(file, ast_node UInt32) UInt32? {
	hid := self.node_for_ast(file, ast_node)
	if hid == HIR_NONE or self.tags[hid.to_int()] != HK_CALL { return null }

	return self.a[hid.to_int()]
}

fn HirModule.decl_of_ast(file, ast_decl UInt32) UInt32? {
	fi := file.to_int()
	if fi < 0 or fi >= self.ast_decls.length().to_int_wrapping() { return null }

	return self.ast_decls[fi].get(ast_decl)
}
