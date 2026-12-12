// Packed SoA MIR -> LLVM IR text emitter (Release backend).
// Emits checked overflow/division traps (exit 134), nominal struct types,
// static MsString literals, `extern fn` declarations, and `msrt_start` bootstrap.
import (
	BytesBuilder from "@std/bytes.ms",
	parse from "@std/data/json.ms",

	c_declare, emit_c_call, emit_c_load, emit_c_store from "./emit_c_call.ms",
	probe_definitions, probe_definitions_for, probe_sym from "./emit_probe.ms",
	emit_sort_functions from "./emit_sort.ms",
	EmitCtx,
	ctx_drop_enum_sym,
	ctx_drop_struct_sym,
	ctx_enum_name,
	ctx_enum_unit_sym,
	ctx_fn_sym,
	ctx_fn_sym_by_name,
	ctx_shape_sym,
	ctx_sort_cmp_sym,
	ctx_sort_key,
	ctx_struct_name,
	ctx_tree_ctor_sym,
	ctx_type_desc_sym,
	ctx_vtable_sym,
	emit_ctx_multi_indexed,
	emit_ctx_single_indexed,
	llvm_ty_ctx,
	map_or_set_idx,
	shape_table_ir_ctx,
	tree_ctor_ir from "./shape.ms",
	MS_EXIT_ABORT,
	MS_HDR_UNWINDING,
	MS_STACK_CELL_HDR,
	MS_STACK_CELL_LIMIT,
	MS_STACK_REGION from "@abi/abi.ms",
	display_source_file from "@abi/source_path.ms",
	C_EXT_SIGN, C_EXT_ZERO, c_ext, c_sig_needed, is_c_struct from "@mir/c_call.ms",
	MirCgu, MirCguPlan, cgu_is_runtime_desc_sym, cgu_type_desc_sym from "@mir/cgu.ms",
	collection_desc_type,
	described_count,
	described_kinds,
	is_collection_desc,
	is_collection_ty,
	is_raw_record,
	kind_span,
	native_symbol,
	result_has_out_slot,
	result_in_place,
	shape_addr_in_param from "@mir/described.ms",
	display_fn_name, is_trace_hidden_adapter from "@mir/display.ms",
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_ENUM_BASE,
	MIR_TY_FLOAT32,
	MIR_TY_FLOAT64,
	MIR_TY_FN_BASE,
	MIR_TY_INT,
	MIR_TY_INT16,
	MIR_TY_INT32,
	MIR_TY_INT8,
	MIR_TY_LIST_BASE,
	MIR_TY_MAP_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_PROMISE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_SET_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MIR_TY_UINT16,
	MIR_TY_UINT32,
	MIR_TY_UINT64,
	MIR_TY_UINT8,
	MIR_TY_VOID,
	MOP_ADD,
	MOP_ADD_CHK,
	MOP_AND,
	MOP_BCONST,
	MOP_BIT_AND,
	MOP_BIT_CLZ,
	MOP_BIT_CTZ,
	MOP_BIT_OR,
	MOP_BIT_POPCNT,
	MOP_BIT_ROTL,
	MOP_BIT_ROTR,
	MOP_BIT_SHL,
	MOP_BIT_SSHR,
	MOP_BIT_USHR,
	MOP_BIT_XOR,
	MOP_BLOCK_PARAM,
	MOP_BOX_COPY_DEEP,
	MOP_BOX_COPY_SHALLOW,
	MOP_BOX_FREE,
	MOP_BRIF,
	MOP_BYTES_DECODE_UTF8,
	MOP_BYTES_INDEX_OF_BYTE,
	MOP_BYTES_VIEW,
	MOP_CALL,
	MOP_CAST,
	MOP_CLOSURE,
	MOP_CLOSURE_BORROW,
	MOP_CLOSURE_SLOT_DROP,
	MOP_CMP_EQ,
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
	MOP_ENV_CLONE,
	MOP_ENV_PAYLOAD,
	MOP_FABS,
	MOP_FCEIL,
	MOP_FCONST,
	MOP_FFLOOR,
	MOP_FIELD_ADDR,
	MOP_FIELD_GET,
	MOP_FIELD_SET,
	MOP_FLOAT_TO_STR,
	MOP_FSQRT,
	MOP_FTRUNC,
	MOP_ICONST,
	MOP_IFACE_BORROW,
	MOP_IFACE_BOX,
	MOP_IFACE_CALL,
	MOP_IFACE_IS,
	MOP_IFACE_OWN,
	MOP_IFACE_SLOT_COPY,
	MOP_IFACE_SLOT_DROP,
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
	MOP_MUL,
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
	MOP_STACK_LOW,
	MOP_STRUCT_INIT,
	MOP_STR_APPEND,
	MOP_STR_CLONE,
	MOP_STR_CONCAT,
	MOP_STR_CONTAINS,
	MOP_STR_ENDS_WITH,
	MOP_STR_EQ,
	MOP_STR_INDEX_OF,
	MOP_STR_IS_EMPTY,
	MOP_STR_JOIN,
	MOP_STR_JOIN_GROW,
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
	MOP_STR_SPLIT_FRAME,
	MOP_STR_STARTS_WITH,
	MOP_STR_TRIM,
	MOP_STR_VIEW,
	MOP_STR_VIEW_BYTES,
	MOP_SUB,
	MOP_SUB_CHK,
	MOP_TASK_GROW,
	MOP_UNWINDING,
	MOP_VALUE_COPY,
	MOP_WRAP_ADD,
	MOP_WRAP_MUL,
	MOP_WRAP_SUB,
	MirFunc,
	MirModule,
	block_param_count,
	edge_args_of,
	is_boxed_opt,
	is_scalar_binop,
	is_scalar_unop,
	mir_is_bytes,
	mir_is_result,
	mir_result_err,
	mir_result_ok,
	mir_scope_of,
	term_targets from "@mir/mir.ms",
	enum_needs_drop,
	struct_field_unowned,
	struct_needs_drop,
	type_is_recursive,
	type_needs_drop from "@mir/needs_drop.ms",
	Layout,
	boxed_case_size,
	boxed_field_offsets,
	is_boxed_enum,
	is_json_tree,
	layout_of from "@mir/shape_image.ms",
	NS_ADDR_IN,
	NS_ADDR_MUT,
	NS_SHAPE,
	NS_TREE_CTOR,
	NS_VALUE_DESC from "@natives/native_sig_types.ms",
)

STATIC_STR_TAG Int := -9223372036854775807 - 1

// The allocator of boxed values: the runtime's, so a block is freed by the allocator
// that made it (mimalloc), not by libc; a program with no runtime has only libc.
fn alloc_fn(module &MirModule) String {
	return if module.uses_runtime { "msrt_alloc" } else { "malloc" }
}

fn free_fn(module &MirModule) String {
	return if module.uses_runtime { "msrt_free" } else { "free" }
}

// The element type of a list type; Bytes is a list of UInt8.
fn list_elem_ty(module &MirModule, lty UInt32) UInt32 {
	if mir_is_bytes(lty) { return MIR_TY_UINT8 }
	return module.list_elems[(lty - MIR_TY_LIST_BASE).to_int()]
}

// A struct field's LLVM type; a `Void` field (`Slot[Void]`) keeps a byte so the struct
// stays valid.
// The optional `name` of type `opt_ty` that holds `payload` (an LLVM value of type
// `pty`). A boxed optional is the address of a heap block holding the payload.
fn emit_some(
	ctx &EmitCtx, module &MirModule, opt_ty UInt32, pty, payload, name &String,
	var lines &List[String]
) Void {
	oty := llvm_ty_ctx(ctx, module, opt_ty)

	if is_boxed_opt(module, opt_ty) {
		size := layout_of(module, opt_ty - MIR_TY_NULLABLE_BASE).size
		lines.append(
			f"  {name} = call ptr @{alloc_fn(module)}(i64 {if size > 0 { size } else { 1 }})"
		)
		lines.append(f"  store {pty} {payload}, ptr {name}")
		return
	}

	lines.append(f"  {name}_h = insertvalue {oty} zeroinitializer, i1 true, 0")

	if opt_ty == MIR_TY_NULLABLE_BASE + MIR_TY_VOID {
		lines.append(f"  {name} = insertvalue {oty} {name}_h, i8 0, 1")
		return
	}

	lines.append(f"  {name} = insertvalue {oty} {name}_h, {pty} {payload}, 1")
}

fn field_ty(ctx &EmitCtx, module &MirModule, ty UInt32) String {
	if ty == MIR_TY_VOID { return "i8" }
	return llvm_ty_ctx(ctx, module, ty)
}

// The `(has, value)` LLVM parameter types of one optional.
fn raw_pair_types(ctx &EmitCtx, module &MirModule, pty UInt32) List[String] {
	inner := pty - MIR_TY_NULLABLE_BASE
	if is_extern_direct(inner) {
		return [
			"i8",
			if inner == MIR_TY_BOOL {
				"i8"
			} else {
				llvm_ty_ctx(ctx, module, inner)
			}
		]
	}
	if is_int_record(module, inner) or is_unit_enum(module, inner) {
		return ["i8", "i64"]
	}

	return ["i8", "ptr"]
}

// The type a shape-reading native's table describes: its first parameter's, else the
// payload of its result.
fn shape_type_of(module &MirModule, callee &MirFunc, ret UInt32) UInt32 {
	addr_idx := shape_addr_in_param(described_kinds(module, callee.name))
	if addr_idx >= 0 and addr_idx < callee.param_count.to_int() {
		return callee.local_types[addr_idx]
	}

	return described_type(module, false, MIR_TY_VOID, ret)
}

fn takes_shape(kinds &List[Int]) Bool => kinds.contains(NS_SHAPE)

// The type a generic native's descriptor stands for: the last value passed by address,
// else the payload of its optional or result.
fn described_type(module &MirModule, has_addressed Bool, addressed, ret UInt32) UInt32 {
	if has_addressed { return addressed }
	if ret >= MIR_TY_NULLABLE_BASE { return ret - MIR_TY_NULLABLE_BASE }
	if ret >= MIR_TY_RESULT_BASE { return mir_result_ok(module, ret) }

	return ret
}

// Whether `ty` is a runtime object held as one word (BigInt): natives take and return
// it by value, not through a pointer. Opaque or multi-field structs (such as Decimal)
// are passed and returned through a pointer instead of extracting field 0.
fn is_word(module &MirModule, ty UInt32) Bool {
	if ty < MIR_TY_STRUCT_BASE or ty >= MIR_TY_ENUM_BASE { return false }

	st := module.structs[(ty - MIR_TY_STRUCT_BASE).to_int()]
	return st.is_word and st.field_types.length() == 1
}

// A payload-less enum (`Stdio`, `DnsKind`, ...): natives take its discriminant as
// `i64`.
fn is_unit_enum(module &MirModule, ty UInt32) Bool {
	if ty < MIR_TY_ENUM_BASE or ty >= MIR_TY_LIST_BASE { return false }

	idx := (ty - MIR_TY_ENUM_BASE).to_int()
	if idx >= module.enums.length().to_int_wrapping() { return false }

	return (
		not module.enums[idx].boxed and module.enums[idx].flat_field_types.is_empty()
	)
}

// Parses a decimal float literal directly to IEEE 754 binary32 once (avoiding
// binary64 -> binary32 double-rounding) and returns its 32-bit bit pattern.
fn float32_literal_bits(text &String) UInt32 {
	var s = text.replace("_", "")
	if s.starts_with("+") { s = s.slice(1, s.length()) }

	v := parse[Float32](s).get_or((s.parse_float() or 0.0).to_float32() or 0.0)
	var bb = BytesBuilder()
	bb.append_float32_le(v)
	return bb.build().uint32_le(0).get_or(0)
}

// A record of one `Int` (`Duration`), which a native takes as that `Int` where it is
// optional.
fn is_int_record(module &MirModule, ty UInt32) Bool {
	if ty < MIR_TY_STRUCT_BASE or ty >= MIR_TY_ENUM_BASE { return false }

	fields := module.structs[(ty - MIR_TY_STRUCT_BASE).to_int()].field_types
	return fields.length() == 1 and fields[0] == MIR_TY_INT
}

// Whether `val_id` is a pointer that a pointer-backed local takes as its target: a
// borrowed field of a record, or the address of a local, which is what the field holds
// once the optimizer has folded the read away.
fn is_borrowed_field_get(module &MirModule, f &MirFunc, val_id UInt32) Bool {
	vi := val_id.to_int()

	if vi > 0 and vi < f.ops.length().to_int_wrapping() {
		op := f.ops[vi]
		if (
			op == MOP_LOCAL_ADDR or op == MOP_FIELD_ADDR or op == MOP_LIST_ELEM_ADDR
			or op == MOP_MAP_ELEM_ADDR
		) {
			return true
		}
	}

	if vi <= 0 or vi >= f.ops.length().to_int_wrapping() or f.ops[vi] != MOP_FIELD_GET {
		return false
	}

	sty := f.tys[f.a[vi].to_int()]
	if sty < MIR_TY_STRUCT_BASE or sty >= MIR_TY_ENUM_BASE { return false }

	si := (sty - MIR_TY_STRUCT_BASE).to_int()
	if si >= module.structs.length().to_int_wrapping() { return false }

	fi := f.b[vi].to_int()
	st := module.structs[si]
	return fi < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[fi]
}

fn is_extern_direct(ty UInt32) Bool {
	return (
		ty == MIR_TY_VOID or ty == MIR_TY_BOOL
		or (ty >= 3 and ty <= 13 and ty != MIR_TY_STRING)
	)
}

// The LLVM attribute for the extension `c_ext` gives a C argument.
fn ext_attr(ty UInt32) String {
	ext := c_ext(ty)
	if ext == C_EXT_ZERO { return " zeroext" }
	if ext == C_EXT_SIGN { return " signext" }

	return ""
}

fn int_bits(ty UInt32) Int {
	if ty == MIR_TY_INT8 or ty == MIR_TY_UINT8 { return 8 }
	if ty == MIR_TY_INT16 or ty == MIR_TY_UINT16 { return 16 }
	if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 { return 32 }

	return 64
}

fn is_unsigned(ty UInt32) Bool => ty >= MIR_TY_UINT8 and ty <= MIR_TY_UINT64

fn hex_digit(n Int) String => "0123456789ABCDEF".slice(
	n.to_uint64_wrapping(), (n + 1).to_uint64_wrapping()
)

fn llvm_escape_bytes(text &String) String {
	raw := text.view_bytes()
	var parts = List[String]()

	for i in 0..raw.length().to_int_wrapping() {
		b := raw.get(i.to_uint64_wrapping()).to_int()

		if b >= 32 and b <= 126 and b != 34 and b != 92 {
			parts.append(
				text.slice(
					i.to_uint64_wrapping(), (i + 1).to_uint64_wrapping()
				)
			)
		} else {
			parts.append(f"\\{hex_digit(b / 16)}{hex_digit(b % 16)}")
		}
	}

	return parts.join("")
}

// The metadata node `!invariant.load` points at: the stack region's header pointer
// never changes while the frame lives, so LLVM may move that load to where it is used.
INVARIANT_NODE Int := 2000000000
// Branch weights for a branch whose first target is the usual one.
LIKELY_NODE Int := 2000000001

// The function's frame address, `%fsp`, and the base of its stack region, `%frg`. A
// region is aligned to its size, so one mask of the frame address finds the cell at its
// end, which holds the recursion limit and the header pointer; the stack check and the
// `unwinding` tests share the one mask. The empty asm hides the frame address's low bits
// from the compiler (on Windows x64 a leaf function's frame pointer is only 8-aligned,
// and the folded mask would read the wrong word).
fn emit_stack_region(var lines &List[String]) Void {
	lines.append("  %ffa = call ptr @llvm.frameaddress.p0(i32 0)")
	lines.append("  %ffi = ptrtoint ptr %ffa to i64")
	lines.append("  %fsp = call i64 asm \"\", \"=r,0\"(i64 %ffi)")
	lines.append(f"  %frg = and i64 %fsp, {-MS_STACK_REGION}")
}

// The address of the running task's `unwinding` byte, into `%ubp`: the cell holds the
// header pointer, and the byte sits at a fixed offset. The header load is invariant, so
// LLVM moves it to where it is used.
fn emit_unwinding_address(var lines &List[String]) Void {
	lines.append(f"  %ubc = add i64 %frg, {MS_STACK_REGION - MS_STACK_CELL_HDR}")
	lines.append("  %ubh = inttoptr i64 %ubc to ptr")
	lines.append(f"  %ubq = load ptr, ptr %ubh, !invariant.load !{INVARIANT_NODE}")
	lines.append(f"  %ubp = getelementptr i8, ptr %ubq, i64 {MS_HDR_UNWINDING}")
}

// The instruction that leaves the function from a trap path: the fault is posted, so
// the function returns an undefined value and its caller, which tests `unwinding` after
// the call, leaves too.
fn leave_text(ctx &EmitCtx, module &MirModule, f &MirFunc) String {
	if f.ret_type == MIR_TY_VOID { return "  ret void" }
	return f"  ret {llvm_ty_ctx(ctx, module, f.ret_type)} zeroinitializer"
}

fn emit_checked_binop(
	uses_runtime Bool, leave, op_name &String, ty, id, a, b UInt32,
	var lines &List[String]
) Void {
	bits := int_bits(ty)
	ity := f"i{bits}"
	sign := if is_unsigned(ty) { "u" } else { "s" }
	intr := f"llvm.{sign}{op_name}.with.overflow.{ity}"
	lines.append(f"  %ov{id} = call \{ {ity}, i1 \} @{intr}({ity} %v{a}, {ity} %v{b})")
	lines.append(f"  %v{id} = extractvalue \{ {ity}, i1 \} %ov{id}, 0")
	lines.append(f"  %of{id} = extractvalue \{ {ity}, i1 \} %ov{id}, 1")
	lines.append(f"  br i1 %of{id}, label %trap{id}, label %ok{id}")
	lines.append(f"trap{id}:")

	if uses_runtime {
		ffn := if int_bits(ty) == 64 and not is_unsigned(ty) {
			"msrt_post_int_overflow"
		} else {
			"msrt_post_int_range"
		}
		lines.append(f"  notail call void @{ffn}() nomerge")
		lines.append(leave.clone())
	} else {
		lines.append(f"  call void @exit(i32 {MS_EXIT_ABORT})")
		lines.append("  unreachable")
	}

	lines.append(f"ok{id}:")
}

// The parts of a `MOP_STR_JOIN` in one allocation: each string's length and each
// integer's digits are found first, the result is opened at the total, and every part
// is written after the one before.
fn emit_str_join(f &MirFunc, id, b UInt32, grow Bool, var lines &List[String]) Void {
	ex := b.to_int()
	n := f.extra[ex].to_int()
	var total = "0"
	first := if grow { 1 } else { 0 }

	for k in first..n {
		v := f.extra[ex + 1 + k]
		vty := f.tys[v.to_int()]
		len_k := f"%jl{id}_{k}"

		if vty == MIR_TY_STRING {
			lines.append(f"  %jt{id}_{k} = extractvalue %MsString %v{v}, 1")
			lines.append(f"  %jk{id}_{k} = lshr i64 %jt{id}_{k}, 62")
			lines.append(f"  %ji{id}_{k} = icmp eq i64 %jk{id}_{k}, 1")
			lines.append(f"  %js{id}_{k} = lshr i64 %jt{id}_{k}, 56")
			lines.append(f"  %jn{id}_{k} = and i64 %js{id}_{k}, 15")
			lines.append(f"  %jo{id}_{k} = and i64 %jt{id}_{k}, 2147483647")
			lines.append(
				f"  {len_k} = select i1 %ji{id}_{k}, i64 %jn{id}_{k}, i64 %jo{id}_{k}"
			)
			lines.append(f"  %jp{id}_{k} = alloca %MsString")
			lines.append(f"  store %MsString %v{v}, ptr %jp{id}_{k}")
		} else {
			bits := int_bits(vty)
			val_ref := if bits < 64 { f"%jx{id}_{k}" } else { f"%v{v}" }

			if bits < 64 {
				ext := if is_unsigned(vty) { "zext" } else { "sext" }
				lines.append(f"  %jx{id}_{k} = {ext} i{bits} %v{v} to i64")
			}

			lines.append(f"  %jp{id}_{k} = alloca [24 x i8]")
			lines.append(
				f"  {len_k} = call i64 @msrt_int_format(i64 {val_ref}, ptr %jp{id}_{k})"
			)
		}

		lines.append(f"  %jc{id}_{k} = add i64 {total}, {len_k}")
		total = f"%jc{id}_{k}"
	}

	lines.append(f"  %jr{id} = alloca %MsJoinFrame")

	if grow {
		// The first part is taken and grown in place: the frame keeps the block it
		// moves out of until the parts have been copied, as a part may view it.
		lines.append(f"  store %MsString %v{f.extra[ex + 1]}, ptr %jr{id}")
		lines.append(
			f"  %jd{id}_{first} = call ptr @msrt_string_extend(ptr %jr{id}, i64 {total})"
		)
	} else {
		lines.append(
			f"  %jd{id}_0 = call ptr @msrt_string_open(i64 {total}, ptr %jr{id})"
		)
	}

	for k in first..n {
		v := f.extra[ex + 1 + k]

		if f.tys[v.to_int()] == MIR_TY_STRING {
			lines.append(
				f"  %jd{id}_{k + 1} = call ptr @msrt_string_write(ptr %jp{id}_{k}, ptr %jd{id}_{k})"
			)
		} else {
			lines.append(
				f"  call void @llvm.memcpy.p0.p0.i64(ptr %jd{id}_{k}, ptr %jp{id}_{k}, i64 %jl{id}_{k}, i1 false)"
			)
			lines.append(
				f"  %jd{id}_{k + 1} = getelementptr i8, ptr %jd{id}_{k}, i64 %jl{id}_{k}"
			)
		}
	}

	if grow {
		lines.append(f"  call void @msrt_string_close(ptr %jr{id})")
	}
	lines.append(f"  %v{id} = load %MsString, ptr %jr{id}")
}

fn emit_str_op(f &MirFunc, op UInt8, id, a, b UInt32, var lines &List[String]) Bool {
	if op == MOP_STR_JOIN or op == MOP_STR_JOIN_GROW {
		emit_str_join(f, id, b, op == MOP_STR_JOIN_GROW, lines)
		return true
	}

	if op == MOP_STR_CONCAT or op == MOP_STR_APPEND {
		sym := if op == MOP_STR_APPEND { "msrt_string_append" } else { "msrt_string_concat" }
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %sb{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{b}, ptr %sb{id}")
		lines.append(f"  %so{id} = alloca %MsString")
		lines.append(f"  call void @{sym}(ptr %sa{id}, ptr %sb{id}, ptr %so{id})")
		lines.append(f"  %v{id} = load %MsString, ptr %so{id}")
		return true
	}

	if (
		op == MOP_STR_EQ or op == MOP_STR_CONTAINS or op == MOP_STR_STARTS_WITH
		or op == MOP_STR_ENDS_WITH
	) {
		sym := if op == MOP_STR_EQ {
			"msrt_string_eq"
		} else if op == MOP_STR_CONTAINS {
			"msrt_string_contains"
		} else if op == MOP_STR_STARTS_WITH {
			"msrt_string_starts_with"
		} else {
			"msrt_string_ends_with"
		}

		if op == MOP_STR_EQ {
			// Identical words are equal; two inline strings (kind bits 01) with
			// different words are not; strings of different lengths are not; anything
			// else compares bytes in the runtime. An inline length sits in bits 56..59,
			// any other in the low 62 bits.
			lines.append(f"  %ap{id} = extractvalue %MsString %v{a}, 0")
			lines.append(f"  %bp{id} = extractvalue %MsString %v{b}, 0")
			lines.append(f"  %al{id} = ptrtoint ptr %ap{id} to i64")
			lines.append(f"  %bl{id} = ptrtoint ptr %bp{id} to i64")
			lines.append(f"  %at{id} = extractvalue %MsString %v{a}, 1")
			lines.append(f"  %bt{id} = extractvalue %MsString %v{b}, 1")
			lines.append(f"  %e0{id} = icmp eq i64 %al{id}, %bl{id}")
			lines.append(f"  %e1{id} = icmp eq i64 %at{id}, %bt{id}")
			lines.append(f"  %same{id} = and i1 %e0{id}, %e1{id}")
			lines.append(f"  %ak{id} = lshr i64 %at{id}, 62")
			lines.append(f"  %bk{id} = lshr i64 %bt{id}, 62")
			lines.append(f"  %ai{id} = icmp eq i64 %ak{id}, 1")
			lines.append(f"  %bi{id} = icmp eq i64 %bk{id}, 1")
			lines.append(f"  %both{id} = and i1 %ai{id}, %bi{id}")
			lines.append(f"  %done0{id} = or i1 %same{id}, %both{id}")

			for side in ["a", "b"] {
				lines.append(f"  %{side}n_0_{id} = lshr i64 %{side}t{id}, 56")
				lines.append(f"  %{side}n_1_{id} = and i64 %{side}n_0_{id}, 15")
				lines.append(f"  %{side}n_2_{id} = and i64 %{side}t{id}, 2147483647")
				lines.append(
					f"  %{side}n_{id} = select i1 %{side}i{id}, i64 %{side}n_1_{id}, i64 %{side}n_2_{id}"
				)
			}

			lines.append(f"  %diff{id} = icmp ne i64 %an_{id}, %bn_{id}")
			lines.append(f"  %done{id} = or i1 %done0{id}, %diff{id}")
			lines.append(f"  br label %se_pre{id}")
			lines.append(f"se_pre{id}:")
			lines.append(f"  br i1 %done{id}, label %se_join{id}, label %se_call{id}")
			lines.append(f"se_call{id}:")
			lines.append(f"  %sa{id} = alloca %MsString")
			lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
			lines.append(f"  %sb{id} = alloca %MsString")
			lines.append(f"  store %MsString %v{b}, ptr %sb{id}")
			lines.append(f"  %sr{id} = call i8 @{sym}(ptr %sa{id}, ptr %sb{id})")
			lines.append(f"  %sc{id} = icmp ne i8 %sr{id}, 0")
			lines.append(f"  br label %se_join{id}")
			lines.append(f"se_join{id}:")
			lines.append(
				f"  %v{id} = phi i1 [ %same{id}, %se_pre{id} ], [ %sc{id}, %se_call{id} ]"
			)
			return true
		}

		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %sb{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{b}, ptr %sb{id}")
		lines.append(f"  %sr{id} = call i8 @{sym}(ptr %sa{id}, ptr %sb{id})")
		lines.append(f"  %v{id} = icmp ne i8 %sr{id}, 0")
		return true
	}

	if op == MOP_STR_LEN or op == MOP_STR_IS_EMPTY {
		// An inline string (kind bits 01) keeps its length in bits 56..59, any other in
		// the low 31 bits of the second word.
		lines.append(f"  %lt{id} = extractvalue %MsString %v{a}, 1")
		lines.append(f"  %lk{id} = lshr i64 %lt{id}, 62")
		lines.append(f"  %li{id} = icmp eq i64 %lk{id}, 1")
		lines.append(f"  %ls{id} = lshr i64 %lt{id}, 56")
		lines.append(f"  %ln{id} = and i64 %ls{id}, 15")
		lines.append(f"  %lo{id} = and i64 %lt{id}, 2147483647")

		length := if op == MOP_STR_LEN { f"%v{id}" } else { f"%lz{id}" }
		lines.append(f"  {length} = select i1 %li{id}, i64 %ln{id}, i64 %lo{id}")
		if op == MOP_STR_IS_EMPTY {
			lines.append(f"  %v{id} = icmp eq i64 %lz{id}, 0")
		}
		return true
	}

	if op == MOP_STR_CLONE {
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %so{id} = alloca %MsString")
		lines.append(f"  call void @msrt_string_clone(ptr %sa{id}, ptr %so{id})")
		lines.append(f"  %v{id} = load %MsString, ptr %so{id}")
		return true
	}

	if op == MOP_STR_SLICE or op == MOP_STR_VIEW {
		sym := if op == MOP_STR_VIEW { "msrt_string_view" } else { "msrt_string_slice" }
		ex := b.to_int()
		s_id := f.extra[ex]
		e_id := f.extra[ex + 1]
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %so{id} = alloca %MsString")
		lines.append(
			f"  call void @{sym}(ptr %sa{id}, i64 %v{s_id}, i64 %v{e_id}, ptr %so{id})"
		)
		lines.append(f"  %v{id} = load %MsString, ptr %so{id}")
		return true
	}

	if op == MOP_INT_TO_STR {
		aty := f.tys[a.to_int()]
		abits := int_bits(aty)
		val_ref := if abits < 64 { f"%ix{id}" } else { f"%v{a}" }

		if abits < 64 {
			ext := if is_unsigned(aty) { "zext" } else { "sext" }
			lines.append(f"  %ix{id} = {ext} i{abits} %v{a} to i64")
		}

		sym := if aty == MIR_TY_UINT64 { "msrt_uint_to_string" } else { "msrt_int_to_string" }
		lines.append(f"  %so{id} = alloca %MsString")
		lines.append(f"  call void @{sym}(i64 {val_ref}, ptr %so{id})")
		lines.append(f"  %v{id} = load %MsString, ptr %so{id}")
		return true
	}

	if op == MOP_STR_VIEW_BYTES {
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %bo{id} = alloca %MsList")
		lines.append(f"  call void @msrt_string_view_bytes(ptr %sa{id}, ptr %bo{id})")
		lines.append(f"  %v{id} = load %MsList, ptr %bo{id}")
		return true
	}

	if op == MOP_STR_SPLIT {
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %sb{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{b}, ptr %sb{id}")
		lines.append(f"  %lo{id} = alloca %MsList")
		lines.append(
			f"  call void @msrt_string_split(ptr %sa{id}, ptr %sb{id}, ptr %lo{id})"
		)
		lines.append(f"  %v{id} = load %MsList, ptr %lo{id}")
		return true
	}

	if op == MOP_STR_LINE_AT {
		ex := b.to_int()
		at_id := f.extra[ex]
		next_id := f.extra[ex + 1]
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %so{id} = alloca %MsString")
		lines.append(
			f"  call void @msrt_string_line_at(ptr %sa{id}, i64 %v{at_id}, ptr %so{id}, ptr %v{next_id})"
		)
		lines.append(f"  %v{id} = load %MsString, ptr %so{id}")
		return true
	}

	if op == MOP_STR_SPLIT_AT {
		ex := b.to_int()
		sep_id := f.extra[ex]
		at_id := f.extra[ex + 1]
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %sb{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{sep_id}, ptr %sb{id}")
		lines.append(f"  %so{id} = alloca %MsString")
		lines.append(
			f"  call void @msrt_string_split_at(ptr %sa{id}, ptr %sb{id}, i64 %v{at_id}, ptr %so{id})"
		)
		lines.append(f"  %v{id} = load %MsString, ptr %so{id}")
		return true
	}

	if op == MOP_STR_SPLIT_FRAME {
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %sb{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{b}, ptr %sb{id}")
		lines.append(f"  %fb{id} = alloca [8 x %MsString]")
		lines.append(f"  %lo{id} = alloca %MsList")
		lines.append(
			f"  call void @msrt_string_split_view_into(ptr %sa{id}, ptr %sb{id}, ptr %fb{id}, ptr %lo{id})"
		)
		lines.append(f"  %v{id} = load %MsList, ptr %lo{id}")
		return true
	}

	if op == MOP_STR_REPLACE {
		ex := b.to_int()
		o_id := f.extra[ex]
		n_id := f.extra[ex + 1]
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %sb{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{o_id}, ptr %sb{id}")
		lines.append(f"  %sc{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{n_id}, ptr %sc{id}")
		lines.append(f"  %so{id} = alloca %MsString")
		lines.append(
			f"  call void @msrt_string_replace(ptr %sa{id}, ptr %sb{id}, ptr %sc{id}, ptr %so{id})"
		)
		lines.append(f"  %v{id} = load %MsString, ptr %so{id}")
		return true
	}

	if op == MOP_STR_TRIM {
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %so{id} = alloca %MsString")
		lines.append(f"  call void @msrt_string_trim(ptr %sa{id}, ptr %so{id})")
		lines.append(f"  %v{id} = load %MsString, ptr %so{id}")
		return true
	}

	if op == MOP_BYTES_DECODE_UTF8 {
		lines.append(f"  %ba{id} = alloca %MsList")
		lines.append(f"  store %MsList %v{a}, ptr %ba{id}")
		lines.append(f"  %so{id} = alloca %MsString")
		lines.append(
			f"  %ok{id} = call i8 @msrt_bytes_decode_utf8(ptr %ba{id}, ptr %so{id})"
		)
		lines.append(f"  %ob{id} = icmp ne i8 %ok{id}, 0")
		lines.append(f"  %sv{id} = load %MsString, ptr %so{id}")
		lines.append(
			f"  %r0_{id} = insertvalue \{ i1, %MsString \} zeroinitializer, i1 %ob{id}, 0"
		)
		lines.append(
			f"  %v{id} = insertvalue \{ i1, %MsString \} %r0_{id}, %MsString %sv{id}, 1"
		)
		return true
	}

	if op == MOP_STR_LAST_INDEX_OF {
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %sb{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{b}, ptr %sb{id}")
		lines.append(f"  %io{id} = alloca i64")
		lines.append(f"  store i64 0, ptr %io{id}")
		lines.append(
			f"  %ok{id} = call i8 @msrt_string_last_index_of(ptr %sa{id}, ptr %sb{id}, ptr %io{id})"
		)
		lines.append(f"  %ob{id} = icmp ne i8 %ok{id}, 0")
		lines.append(f"  %iv{id} = load i64, ptr %io{id}")
		lines.append(
			f"  %r0_{id} = insertvalue \{ i1, i64 \} zeroinitializer, i1 %ob{id}, 0"
		)
		lines.append(f"  %v{id} = insertvalue \{ i1, i64 \} %r0_{id}, i64 %iv{id}, 1")
		return true
	}

	if op == MOP_STR_REPEAT {
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %so{id} = alloca %MsString")
		lines.append(
			f"  call void @msrt_string_repeat(ptr %sa{id}, i64 %v{b}, ptr %so{id})"
		)
		lines.append(f"  %v{id} = load %MsString, ptr %so{id}")
		return true
	}

	if op == MOP_STR_SCALAR_LEN {
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %v{id} = call i64 @msrt_string_scalar_length(ptr %sa{id})")
		return true
	}

	if op == MOP_STR_INDEX_OF {
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %sb{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{b}, ptr %sb{id}")
		lines.append(f"  %io{id} = alloca i64")
		lines.append(f"  store i64 0, ptr %io{id}")
		lines.append(
			f"  %ok{id} = call i8 @msrt_string_index_of(ptr %sa{id}, ptr %sb{id}, ptr %io{id})"
		)
		lines.append(f"  %ob{id} = icmp ne i8 %ok{id}, 0")
		lines.append(f"  %iv{id} = load i64, ptr %io{id}")
		lines.append(
			f"  %r0_{id} = insertvalue \{ i1, i64 \} zeroinitializer, i1 %ob{id}, 0"
		)
		lines.append(f"  %v{id} = insertvalue \{ i1, i64 \} %r0_{id}, i64 %iv{id}, 1")
		return true
	}

	if op == MOP_STR_LOWER {
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %so{id} = alloca %MsString")
		lines.append(f"  call void @msrt_string_lower(ptr %sa{id}, ptr %so{id})")
		lines.append(f"  %v{id} = load %MsString, ptr %so{id}")
		return true
	}

	if op == MOP_STR_PARSE_INT {
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %io{id} = alloca i64")
		lines.append(f"  store i64 0, ptr %io{id}")
		lines.append(
			f"  %ok{id} = call i8 @msrt_string_parse_int(ptr %sa{id}, ptr %io{id})"
		)
		lines.append(f"  %ob{id} = icmp ne i8 %ok{id}, 0")
		lines.append(f"  %iv{id} = load i64, ptr %io{id}")
		lines.append(
			f"  %r0_{id} = insertvalue \{ i1, i64 \} zeroinitializer, i1 %ob{id}, 0"
		)
		lines.append(f"  %v{id} = insertvalue \{ i1, i64 \} %r0_{id}, i64 %iv{id}, 1")
		return true
	}

	if op == MOP_STR_SCALAR_TEXT {
		// The scalar that starts at byte `b`. A byte below 0x80 is the whole scalar,
		// and an inline string of one byte is that byte with the kind and length bits
		// set; a longer scalar is built by the runtime. A string's bytes are in its
		// words when it is inline, else behind its pointer.
		lines.append(f"  %ct{id} = extractvalue %MsString %v{a}, 1")
		lines.append(f"  %ck{id} = lshr i64 %ct{id}, 62")
		lines.append(f"  %ci{id} = icmp eq i64 %ck{id}, 1")
		lines.append(f"  %cp{id} = extractvalue %MsString %v{a}, 0")
		lines.append(f"  %cw{id} = ptrtoint ptr %cp{id} to i64")
		lines.append(f"  %cs{id} = mul i64 %v{b}, 8")
		lines.append(f"  %cx{id} = icmp ult i64 %v{b}, 8")
		lines.append(f"  %cl{id} = lshr i64 %cw{id}, %cs{id}")
		lines.append(f"  %ch{id} = and i64 %ct{id}, 72057594037927935")
		lines.append(f"  br i1 %ci{id}, label %sc_in{id}, label %sc_heap{id}")
		lines.append(f"sc_in{id}:")
		lines.append(f"  %cs2_{id} = sub i64 %v{b}, 8")
		lines.append(f"  %cs3_{id} = mul i64 %cs2_{id}, 8")
		lines.append(f"  %cs4_{id} = select i1 %cx{id}, i64 0, i64 %cs3_{id}")
		lines.append(f"  %cl2_{id} = lshr i64 %ch{id}, %cs4_{id}")
		lines.append(f"  %cb0_{id} = select i1 %cx{id}, i64 %cl{id}, i64 %cl2_{id}")
		lines.append(f"  br label %sc_join{id}")
		lines.append(f"sc_heap{id}:")
		lines.append(f"  %cq{id} = getelementptr i8, ptr %cp{id}, i64 %v{b}")
		lines.append(f"  %cb1x{id} = load i8, ptr %cq{id}")
		lines.append(f"  %cb1_{id} = zext i8 %cb1x{id} to i64")
		lines.append(f"  br label %sc_join{id}")
		lines.append(f"sc_join{id}:")
		lines.append(
			f"  %cb2_{id} = phi i64 [ %cb0_{id}, %sc_in{id} ], [ %cb1_{id}, %sc_heap{id} ]"
		)
		lines.append(f"  %cb{id} = and i64 %cb2_{id}, 255")
		lines.append(f"  %cascii{id} = icmp ult i64 %cb{id}, 128")
		lines.append(f"  br i1 %cascii{id}, label %sc_fast{id}, label %sc_slow{id}")
		lines.append(f"sc_fast{id}:")
		lines.append(f"  %cfp{id} = inttoptr i64 %cb{id} to ptr")
		lines.append(
			f"  %cf0_{id} = insertvalue %MsString zeroinitializer, ptr %cfp{id}, 0"
		)
		lines.append(
			f"  %cf{id} = insertvalue %MsString %cf0_{id}, i64 4683743612465315840, 1"
		)
		lines.append(f"  br label %sc_done{id}")
		lines.append(f"sc_slow{id}:")
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %so{id} = alloca %MsString")
		lines.append(
			f"  call void @msrt_string_scalar_text(ptr %sa{id}, i64 %v{b}, ptr %so{id})"
		)
		lines.append(f"  %cr{id} = load %MsString, ptr %so{id}")
		lines.append(f"  br label %sc_done{id}")
		lines.append(f"sc_done{id}:")
		lines.append(
			f"  %v{id} = phi %MsString [ %cf{id}, %sc_fast{id} ], [ %cr{id}, %sc_slow{id} ]"
		)
		return true
	}

	if op == MOP_STR_LINES {
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  %lo{id} = alloca %MsList")
		lines.append(f"  call void @msrt_string_lines(ptr %sa{id}, ptr %lo{id})")
		lines.append(f"  %v{id} = load %MsList, ptr %lo{id}")
		return true
	}

	if op == MOP_BYTES_INDEX_OF_BYTE {
		ex := b.to_int()
		val_id := f.extra[ex]
		st_id := f.extra[ex + 1]
		lines.append(f"  %ba{id} = alloca %MsList")
		lines.append(f"  store %MsList %v{a}, ptr %ba{id}")
		lines.append(f"  %io{id} = alloca i64")
		lines.append(f"  store i64 0, ptr %io{id}")

		vty := f.tys[val_id.to_int()]
		var byte_ref = f"%v{val_id}"

		if int_bits(vty) < 64 {
			ext := if is_unsigned(vty) { "zext" } else { "sext" }
			lines.append(f"  %bx{id} = {ext} i{int_bits(vty)} %v{val_id} to i64")
			byte_ref = f"%bx{id}"
		}

		lines.append(
			f"  %ok{id} = call i8 @msrt_bytes_index_of_byte(ptr %ba{id}, i64 {byte_ref}, i64 %v{st_id}, ptr %io{id})"
		)
		lines.append(f"  %ob{id} = icmp ne i8 %ok{id}, 0")
		lines.append(f"  %iv{id} = load i64, ptr %io{id}")
		lines.append(
			f"  %r0_{id} = insertvalue \{ i1, i64 \} zeroinitializer, i1 %ob{id}, 0"
		)
		lines.append(f"  %v{id} = insertvalue \{ i1, i64 \} %r0_{id}, i64 %iv{id}, 1")
		return true
	}

	if op == MOP_BYTES_VIEW {
		ex := b.to_int()
		st_id := f.extra[ex]
		en_id := f.extra[ex + 1]
		lines.append(f"  %ba{id} = alloca %MsList")
		lines.append(f"  store %MsList %v{a}, ptr %ba{id}")
		lines.append(f"  %bo{id} = alloca %MsList")
		lines.append(
			f"  call void @msrt_bytes_view(ptr %ba{id}, i64 %v{st_id}, i64 %v{en_id}, ptr %bo{id})"
		)
		lines.append(f"  %v{id} = load %MsList, ptr %bo{id}")
		return true
	}

	return false
}

// The block a checked access can leave for when it faults: the exit the test that
// follows it branches to. That test must be the last instruction of the block and the
// one its branch reads; otherwise -1.
fn unwind_exit_after(f &MirFunc, insts &List[UInt32], term UInt32, ii Int) Int {
	if ii + 2 != insts.length().to_int_wrapping() or term == MIR_NONE { return -1 }
	if f.ops[insts[ii + 1].to_int()] != MOP_UNWINDING { return -1 }
	if f.ops[term.to_int()] != MOP_BRIF or f.a[term.to_int()] != insts[ii + 1] {
		return (-1)
	}

	exit := f.extra[f.b[term.to_int()].to_int()].to_int()
	if exit >= f.blocks.length().to_int_wrapping() or not f.blocks[exit].leaves {
		return -1
	}

	// The fault path is an edge of its own into the exit and passes what the branch's
	// edge does, so a value the access or the test defines is not there to pass.
	for arg in edge_args_of(f, term, 0) {
		for k in ii..insts.length().to_int_wrapping() {
			if insts[k] == arg { return -1 }
		}
	}
	return exit
}

// The index check of a list access: an index counts from the end when it is negative,
// and one still outside the list faults. Leaves `%ri<id>` the index to use and the
// access's `ok<id>` block open. `idx` is the index operand, `ln` the list's length.
fn emit_index_check(
	ctx &EmitCtx, module &MirModule, f &MirFunc, id UInt32, idx, ln &String,
	var lines &List[String], fall_done Bool = false, exit_block, mutator Int = -1
) Void {
	lines.append(f"  %il{id} = icmp ult i64 {idx}, {ln}")
	lines.append(f"  br i1 %il{id}, label %in{id}, label %wr{id}, !prof !{LIKELY_NODE}")
	lines.append(f"in{id}:")
	lines.append(f"  br label %ok{id}")
	lines.append(f"wr{id}:")
	lines.append(f"  %iw{id} = add nsw i64 {idx}, {ln}")
	lines.append(f"  %iv{id} = icmp ult i64 %iw{id}, {ln}")
	lines.append(f"  br i1 %iv{id}, label %ok{id}, label %trap{id}")
	lines.append(f"trap{id}:")

	if module.uses_runtime {
		// A list mutator names itself in the fault (the runtime's list-index fault);
		// a read says only the index and the length.
		if mutator >= 0 {
			lines.append(
				f"  notail call void @msrt_post_list_index(i64 {mutator}, i64 {idx}, i64 {ln}) nomerge"
			)
		} else {
			lines.append(
				f"  notail call void @msrt_post_index(i64 {idx}, i64 {ln}) nomerge"
			)
		}

		if exit_block >= 0 {
			// The unwinding test that follows would be taken: go to its exit.
			lines.append(f"  br label %bb{exit_block}")
		} else if fall_done {
			// The unwinding test that follows reads the byte here, where a fault was
			// posted, and is the constant false where the index was in range.
			lines.append(f"  %ut{id} = load i8, ptr %ubp")
			lines.append(f"  br label %done{id}")
		} else {
			lines.append(leave_text(ctx, module, f))
		}
	} else {
		lines.append(f"  call void @exit(i32 {MS_EXIT_ABORT})")
		lines.append("  unreachable")
	}

	lines.append(f"ok{id}:")
	lines.append(f"  %ri{id} = phi i64 [ {idx}, %in{id} ], [ %iw{id}, %wr{id} ]")
}

fn emit_list_op(
	ctx &EmitCtx, module &MirModule, f &MirFunc, op UInt8, ty, id, a, b UInt32,
	var lines &List[String], next_is_unwind Bool = false, exit_block Int = -1
) Bool {
	if op == MOP_LIST_NEW {
		lines.append(f"  %v{id} = insertvalue %MsList zeroinitializer, i64 0, 1")
		return true
	}

	if op == MOP_LIST_NEW_CAP {
		// A reserve is a hint: below 0 it reserves nothing, past 2^27 items it is
		// capped.
		ety := llvm_item_ty(ctx, module, list_elem_ty(module, ty))
		lines.append(
			f"  %sz{id} = ptrtoint ptr getelementptr ({ety}, ptr null, i32 1) to i64"
		)
		lines.append(f"  %c0{id} = call i64 @llvm.smax.i64(i64 %v{a}, i64 0)")
		lines.append(f"  %c1{id} = call i64 @llvm.smin.i64(i64 %c0{id}, i64 134217728)")
		lines.append(f"  %gh{id} = alloca %MsList")
		lines.append(f"  store %MsList zeroinitializer, ptr %gh{id}")
		lines.append(
			f"  call void @ms_list_reserve(ptr %gh{id}, i64 %sz{id}, i64 %c1{id})"
		)
		lines.append(f"  %v{id} = load %MsList, ptr %gh{id}")
		return true
	}

	if op == MOP_LIST_LEN {
		lines.append(f"  %v{id} = extractvalue %MsList %v{a}, 1")
		return true
	}

	if op == MOP_LIST_APPEND {
		lty := f.tys[a.to_int()]
		ety := llvm_item_ty(ctx, module, list_elem_ty(module, lty))
		lines.append(
			f"  %sz{id} = ptrtoint ptr getelementptr ({ety}, ptr null, i32 1) to i64"
		)

		// A list that owns a buffer with room takes no call; only a full one or a view
		// (capacity 0) goes to the runtime.
		lines.append(f"  %lnp{id} = getelementptr %MsList, ptr %v{a}, i32 0, i32 1")
		lines.append(f"  %cpp{id} = getelementptr %MsList, ptr %v{a}, i32 0, i32 2")
		lines.append(f"  %len{id} = load i64, ptr %lnp{id}")
		lines.append(f"  %cap{id} = load i64, ptr %cpp{id}")
		lines.append(f"  %full{id} = icmp uge i64 %len{id}, %cap{id}")
		lines.append(f"  br i1 %full{id}, label %la_grow{id}, label %la_fast{id}")
		lines.append(f"la_fast{id}:")
		lines.append(f"  %dpp{id} = getelementptr %MsList, ptr %v{a}, i32 0, i32 0")
		lines.append(f"  %dat{id} = load ptr, ptr %dpp{id}")
		lines.append(f"  %fs{id} = getelementptr {ety}, ptr %dat{id}, i64 %len{id}")
		lines.append(f"  %nl{id} = add i64 %len{id}, 1")
		lines.append(f"  store i64 %nl{id}, ptr %lnp{id}")
		lines.append(f"  br label %la_join{id}")
		lines.append(f"la_grow{id}:")

		// The runtime grows a copy of the header, so the list's own slot never has its
		// address taken and stays in registers across the loop.
		lines.append(f"  %gh{id} = alloca %MsList")
		lines.append(f"  %go{id} = load %MsList, ptr %v{a}")
		lines.append(f"  store %MsList %go{id}, ptr %gh{id}")
		lines.append(
			f"  %gs{id} = call ptr @ms_list_extend_grow(ptr %gh{id}, i64 %sz{id}, i64 1)"
		)
		lines.append(f"  %gn{id} = load %MsList, ptr %gh{id}")
		lines.append(f"  store %MsList %gn{id}, ptr %v{a}")
		lines.append(f"  br label %la_join{id}")
		lines.append(f"la_join{id}:")
		lines.append(
			f"  %sl{id} = phi ptr [ %fs{id}, %la_fast{id} ], [ %gs{id}, %la_grow{id} ]"
		)
		lines.append(f"  store {ety} {item_operand(f, b, ety)}, ptr %sl{id}")
		return true
	}

	if op == MOP_LIST_GET {
		ety := llvm_item_ty(ctx, module, ty)
		lines.append(f"  %ln{id} = extractvalue %MsList %v{a}, 1")

		direct := module.uses_runtime and exit_block >= 0
		fall := module.uses_runtime and next_is_unwind and not direct
		emit_index_check(
			ctx, module, f, id, f"%v{b}", f"%ln{id}", lines, fall,
			if direct { exit_block } else { -1 }
		)
		lines.append(f"  %dp{id} = extractvalue %MsList %v{a}, 0")
		lines.append(
			f"  %ep{id} = getelementptr inbounds {ety}, ptr %dp{id}, i64 %ri{id}"
		)

		if fall {
			lines.append(f"  %lv{id} = load {ety}, ptr %ep{id}")
			lines.append(f"  br label %done{id}")
			lines.append(f"done{id}:")
			lines.append(
				f"  %v{id} = phi {ety} [ zeroinitializer, %trap{id} ], [ %lv{id}, %ok{id} ]"
			)
			lines.append(f"  %uw{id} = phi i8 [ %ut{id}, %trap{id} ], [ 0, %ok{id} ]")
		} else {
			lines.append(f"  %v{id} = load {ety}, ptr %ep{id}")
		}

		return true
	}

	if op == MOP_LIST_ELEM_ADDR {
		base_ty := f.tys[a.to_int()]

		if is_c_struct(module, base_ty) {
			arr_len := (
				module
				.structs[(base_ty - MIR_TY_STRUCT_BASE).to_int()]
				.field_types
				.length()
			)
			ety := llvm_ty_ctx(ctx, module, ty)
			lines.append(f"  %coob{id} = icmp uge i64 %v{b}, {arr_len}")
			lines.append(
				f"  br i1 %coob{id}, label %coob_fail_{id}, label %coob_ok_{id}"
			)
			lines.append(f"coob_fail_{id}:")

			if module.uses_runtime {
				lines.append(
					f"  notail call void @msrt_post_index(i64 %v{b}, i64 {arr_len}) nomerge"
				)
				lines.append(leave_text(ctx, module, f))
			} else {
				lines.append(f"  call void @exit(i32 {MS_EXIT_ABORT})")
				lines.append("  unreachable")
			}

			lines.append(f"coob_ok_{id}:")
			lines.append(
				f"  %v{id} = getelementptr inbounds {ety}, ptr %v{a}, i64 %v{b}"
			)
			return true
		}

		ety := llvm_item_ty(ctx, module, ty)
		lines.append(f"  %lv{id} = load %MsList, ptr %v{a}")
		lines.append(f"  %ln{id} = extractvalue %MsList %lv{id}, 1")
		emit_index_check(ctx, module, f, id, f"%v{b}", f"%ln{id}", lines)
		lines.append(f"  %dp{id} = extractvalue %MsList %lv{id}, 0")
		lines.append(
			f"  %v{id} = getelementptr inbounds {ety}, ptr %dp{id}, i64 %ri{id}"
		)
		return true
	}

	if op == MOP_LIST_SET {
		lty := f.tys[a.to_int()]
		ety := llvm_item_ty(ctx, module, list_elem_ty(module, lty))
		ex := b.to_int()
		idx_v := f.extra[ex]
		val_v := f.extra[ex + 1]
		lines.append(f"  %lv{id} = load %MsList, ptr %v{a}")
		lines.append(f"  %ln{id} = extractvalue %MsList %lv{id}, 1")

		direct := module.uses_runtime and exit_block >= 0
		fall := module.uses_runtime and next_is_unwind and not direct
		emit_index_check(
			ctx, module, f, id, f"%v{idx_v}", f"%ln{id}", lines, fall,
			if direct { exit_block } else { -1 }, 2
		)
		lines.append(f"  %dp{id} = extractvalue %MsList %lv{id}, 0")
		lines.append(
			f"  %ep{id} = getelementptr inbounds {ety}, ptr %dp{id}, i64 %ri{id}"
		)

		if fall {
			if ty != MIR_TY_VOID {
				lines.append(f"  %ov{id} = load {ety}, ptr %ep{id}")
			}
			lines.append(f"  store {ety} {item_operand(f, val_v, ety)}, ptr %ep{id}")
			lines.append(f"  br label %done{id}")
			lines.append(f"done{id}:")
			if ty != MIR_TY_VOID {
				lines.append(
					f"  %v{id} = phi {ety} [ zeroinitializer, %trap{id} ], [ %ov{id}, %ok{id} ]"
				)
			}
			lines.append(f"  %uw{id} = phi i8 [ %ut{id}, %trap{id} ], [ 0, %ok{id} ]")
		} else {
			if ty != MIR_TY_VOID {
				lines.append(f"  %v{id} = load {ety}, ptr %ep{id}")
			}
			lines.append(f"  store {ety} {item_operand(f, val_v, ety)}, ptr %ep{id}")
		}

		return true
	}

	if op == MOP_LIST_CLEAR {
		lines.append(
			f"  %lp{id} = getelementptr inbounds %MsList, ptr %v{a}, i32 0, i32 1"
		)
		lines.append(f"  store i64 0, ptr %lp{id}")
		return true
	}

	if op == MOP_LIST_POP {
		oty := llvm_ty_ctx(ctx, module, ty)

		// A list of optionals pops an optional: the element is the answer, as an
		// optional of an optional is the optional itself.
		elem_ty := list_elem_ty(module, f.tys[a.to_int()])
		ety := llvm_item_ty(ctx, module, elem_ty)
		lines.append(f"  %lv{id} = load %MsList, ptr %v{a}")
		lines.append(f"  %ln{id} = extractvalue %MsList %lv{id}, 1")
		lines.append(f"  %em{id} = icmp eq i64 %ln{id}, 0")
		lines.append(f"  %pr{id} = alloca {oty}")
		lines.append(f"  br i1 %em{id}, label %pop_empty{id}, label %pop_ok{id}")
		lines.append(f"pop_empty{id}:")
		lines.append(f"  store {oty} zeroinitializer, ptr %pr{id}")
		lines.append(f"  br label %pop_done{id}")
		lines.append(f"pop_ok{id}:")
		lines.append(f"  %nl{id} = sub i64 %ln{id}, 1")
		lines.append(
			f"  %lp{id} = getelementptr inbounds %MsList, ptr %v{a}, i32 0, i32 1"
		)
		lines.append(f"  store i64 %nl{id}, ptr %lp{id}")
		lines.append(f"  %dp{id} = extractvalue %MsList %lv{id}, 0")
		lines.append(
			f"  %ep{id} = getelementptr inbounds {ety}, ptr %dp{id}, i64 %nl{id}"
		)
		lines.append(f"  %ev{id} = load {ety}, ptr %ep{id}")

		if elem_ty == ty {
			lines.append(f"  store {oty} %ev{id}, ptr %pr{id}")
		} else {
			emit_some(ctx, module, ty, ety, f"%ev{id}", f"%p1_{id}", lines)
			lines.append(f"  store {oty} %p1_{id}, ptr %pr{id}")
		}

		lines.append(f"  br label %pop_done{id}")
		lines.append(f"pop_done{id}:")
		lines.append(f"  %v{id} = load {oty}, ptr %pr{id}")
		return true
	}

	if op == MOP_LIST_JOIN {
		lty := f.tys[a.to_int()]
		ed := ctx_type_desc_sym(ctx, module, list_elem_ty(module, lty))
		lines.append(f"  %la{id} = alloca %MsList")
		lines.append(f"  store %MsList %v{a}, ptr %la{id}")
		lines.append(f"  %sb{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{b}, ptr %sb{id}")
		lines.append(f"  %so{id} = alloca %MsString")
		lines.append(
			f"  %jr{id} = call i8 @msrt_list_join_fast(ptr %la{id}, ptr {ed}, ptr %sb{id}, ptr %so{id})"
		)
		lines.append(f"  %v{id} = load %MsString, ptr %so{id}")
		return true
	}

	if op == MOP_VALUE_COPY {
		vty := llvm_ty_ctx(ctx, module, ty)
		lines.append(f"  %ca{id} = alloca {vty}")
		lines.append(f"  store {vty} %v{a}, ptr %ca{id}")
		lines.append(f"  %co{id} = alloca {vty}")

		if type_needs_drop(module, ty) {
			lines.append(
				f"  call void @msrt_slot_copy(ptr {ctx_type_desc_sym(ctx, module, ty)}, ptr %ca{id}, ptr %co{id})"
			)
		} else {
			lines.append(f"  store {vty} %v{a}, ptr %co{id}")
		}

		lines.append(f"  %v{id} = load {vty}, ptr %co{id}")
		return true
	}

	if op == MOP_LIST_CLONE {
		ed := ctx_type_desc_sym(ctx, module, list_elem_ty(module, ty))
		lines.append(f"  %la{id} = alloca %MsList")
		lines.append(f"  store %MsList %v{a}, ptr %la{id}")
		lines.append(f"  %lo{id} = alloca %MsList")
		lines.append(
			f"  call void @msrt_list_clone(ptr %la{id}, ptr {ed}, ptr %lo{id})"
		)
		lines.append(f"  %v{id} = load %MsList, ptr %lo{id}")
		return true
	}

	if op == MOP_LIST_EXTEND {
		lty := f.tys[a.to_int()]
		ed := ctx_type_desc_sym(ctx, module, list_elem_ty(module, lty))
		lines.append(f"  %lb{id} = alloca %MsList")
		lines.append(f"  store %MsList %v{b}, ptr %lb{id}")
		lines.append(f"  call void @msrt_list_extend(ptr %v{a}, ptr {ed}, ptr %lb{id})")
		return true
	}

	if op == MOP_LIST_SORT {
		lty := f.tys[a.to_int()]
		et := list_elem_ty(module, lty)
		cmp := scalar_cmp_sym(et)

		if not cmp.is_empty() {
			ed := ctx_type_desc_sym(ctx, module, et)
			lines.append(
				f"  call void @msrt_list_sort_in_place(ptr %v{a}, ptr {ed}, ptr {cmp}, ptr null)"
			)
		} else {
			lines.append(f"  call void @msrt_list_sort_ints(ptr %v{a}, i64 {b})")
		}

		return true
	}

	if op == MOP_LIST_SORT_CMP and f.ops[b.to_int()] == MOP_CLOSURE {
		// The closure is built here, so its code is known: the sort made for it calls
		// the code directly (`emit_generated_sorts`).
		et := list_elem_ty(module, f.tys[a.to_int()])
		lines.append(f"  %sce_raw{id} = extractvalue \{ ptr, ptr \} %v{b}, 1")
		lines.append(f"  %scei{id} = ptrtoint ptr %sce_raw{id} to i64")
		lines.append(f"  %scem{id} = and i64 %scei{id}, -2")
		lines.append(f"  %sce{id} = inttoptr i64 %scem{id} to ptr")
		lines.append(
			f"  call void @.sort.{ctx_sort_key(ctx, module, et, f.a[b.to_int()].to_int())}(ptr %v{a}, ptr %sce{id})"
		)
		return true
	}

	if op == MOP_LIST_SORT_CMP {
		et := list_elem_ty(module, f.tys[a.to_int()])
		ed := ctx_type_desc_sym(ctx, module, et)

		// The runtime sort calls `@.sortcmp.T(closure, a, b)`, which loads the two
		// elements and calls the compare closure.
		lines.append(f"  %sc{id} = alloca \{ ptr, ptr \}")
		lines.append(f"  store \{ ptr, ptr \} %v{b}, ptr %sc{id}")
		lines.append(
			f"  call void @msrt_list_sort_in_place(ptr %v{a}, ptr {ed}, ptr {ctx_sort_cmp_sym(ctx, module, et)}, ptr %sc{id})"
		)
		return true
	}

	if op == MOP_LIST_REMOVE {
		lty := f.tys[a.to_int()]
		elem_ty := list_elem_ty(module, lty)
		ed := ctx_type_desc_sym(ctx, module, elem_ty)

		if ty != MIR_TY_VOID {
			ety := llvm_ty_ctx(ctx, module, ty)
			lines.append(f"  %tk{id} = alloca %MsList")
			lines.append(
				f"  call void @msrt_list_remove_take(ptr %v{a}, ptr {ed}, i64 %v{b}, ptr %tk{id})"
			)
			lines.append(f"  %tp{id} = load ptr, ptr %tk{id}")
			lines.append(f"  %tn{id} = icmp ne ptr %tp{id}, null")
			lines.append(f"  br i1 %tn{id}, label %rm_ok{id}, label %rm_nil{id}")
			lines.append(f"rm_ok{id}:")
			lines.append(f"  %rv{id} = load {ety}, ptr %tp{id}")
			lines.append(f"  call void @{free_fn(module)}(ptr %tp{id})")
			lines.append(f"  br label %rm_done{id}")
			lines.append(f"rm_nil{id}:")
			lines.append(f"  br label %rm_done{id}")
			lines.append(f"rm_done{id}:")
			lines.append(
				f"  %v{id} = phi {ety} [ %rv{id}, %rm_ok{id} ], [ zeroinitializer, %rm_nil{id} ]"
			)
			return true
		}

		lines.append(f"  call void @msrt_list_remove(ptr %v{a}, ptr {ed}, i64 %v{b})")
		return true
	}

	if op == MOP_LIST_SPLICE {
		lty := f.tys[a.to_int()]
		elem_ty := list_elem_ty(module, lty)
		ed := ctx_type_desc_sym(ctx, module, elem_ty)
		ex := b.to_int()
		start_v := f.extra[ex]
		count_v := f.extra[ex + 1]
		repl_v := f.extra[ex + 2]
		lines.append(f"  %lsr{id} = alloca %MsList")
		lines.append(f"  store %MsList %v{repl_v}, ptr %lsr{id}")

		if ty != MIR_TY_VOID {
			lines.append(f"  %tk{id} = alloca %MsList")
			lines.append(
				f"  call void @msrt_list_splice_take(ptr %v{a}, ptr {ed}, i64 %v{start_v}, i64 %v{count_v}, ptr %lsr{id}, ptr %tk{id})"
			)
			lines.append(f"  %v{id} = load %MsList, ptr %tk{id}")
			return true
		}

		lines.append(
			f"  call void @msrt_list_splice(ptr %v{a}, ptr {ed}, i64 %v{start_v}, i64 %v{count_v}, ptr %lsr{id})"
		)
		return true
	}

	if op == MOP_LIST_INSERT {
		lty := f.tys[a.to_int()]
		elem_ty := list_elem_ty(module, lty)
		ed := ctx_type_desc_sym(ctx, module, elem_ty)
		ety := llvm_item_ty(ctx, module, elem_ty)
		ex := b.to_int()
		idx_v := f.extra[ex]
		val_v := f.extra[ex + 1]
		lines.append(f"  %li{id} = alloca {ety}")
		lines.append(f"  store {ety} {item_operand(f, val_v, ety)}, ptr %li{id}")
		lines.append(
			f"  call void @msrt_list_insert(ptr %v{a}, ptr {ed}, i64 %v{idx_v}, ptr %li{id})"
		)
		return true
	}

	if op == MOP_LIST_REPEAT {
		ed := ctx_type_desc_sym(ctx, module, list_elem_ty(module, ty))
		lines.append(f"  %la{id} = alloca %MsList")
		lines.append(f"  store %MsList %v{a}, ptr %la{id}")
		lines.append(f"  %lo{id} = alloca %MsList")
		lines.append(
			f"  call void @msrt_list_repeat(ptr %la{id}, ptr {ed}, i64 %v{b}, ptr %lo{id})"
		)
		lines.append(f"  %v{id} = load %MsList, ptr %lo{id}")
		return true
	}

	return false
}

fn emit_map_op(
	ctx &EmitCtx, module &MirModule, f &MirFunc, op UInt8, ty, id, a, b UInt32,
	var lines &List[String]
) Bool {
	if op == MOP_MAP_NEW {
		lines.append(f"  %v{id} = insertvalue %MsMap zeroinitializer, i64 0, 2")
		return true
	}

	if op == MOP_MAP_LEN {
		lines.append(f"  %v{id} = extractvalue %MsMap %v{a}, 2")
		return true
	}

	if op == MOP_MAP_ELEM_ADDR {
		mi := map_or_set_idx(f.tys[a.to_int()])
		kt := module.map_keys[mi]
		vt := module.map_vals[mi]
		kty := llvm_ty_ctx(ctx, module, kt)
		kd := ctx_type_desc_sym(ctx, module, kt)
		vd := ctx_type_desc_sym(ctx, module, vt)
		lines.append(f"  %mk{id} = alloca {kty}")
		lines.append(f"  store {kty} %v{b}, ptr %mk{id}")

		probe := probe_sym(module, f.tys[a.to_int()])

		if probe.is_empty() {
			lines.append(
				f"  %v{id} = call ptr @msrt_map_get_ptr(ptr %v{a}, ptr {kd}, ptr {vd}, ptr %mk{id})"
			)
		} else {
			lines.append(f"  %v{id} = call ptr {probe}(ptr %v{a}, ptr %mk{id})")
		}

		return true
	}

	if op == MOP_MAP_UPDATE {
		mi := map_or_set_idx(f.tys[a.to_int()])
		kt := module.map_keys[mi]
		vt := module.map_vals[mi]
		kty := llvm_ty_ctx(ctx, module, kt)
		vty := llvm_ty_ctx(ctx, module, vt)
		kd := ctx_type_desc_sym(ctx, module, kt)
		vd := ctx_type_desc_sym(ctx, module, vt)
		ex := b.to_int()
		kv := f.extra[ex]
		iv := f.extra[ex + 1]
		cl := f.extra[ex + 2]

		// One probe finds the entry of a present key, and the change runs on the value
		// in place; an absent key takes the changed `initial` through the runtime's
		// add.
		lines.append(f"  %mk{id} = alloca {kty}")
		lines.append(f"  store {kty} %v{kv}, ptr %mk{id}")

		probe := probe_sym(module, f.tys[a.to_int()])

		if probe.is_empty() {
			lines.append(
				f"  %mp{id} = call ptr @msrt_map_get_ptr(ptr %v{a}, ptr {kd}, ptr {vd}, ptr %mk{id})"
			)
		} else {
			lines.append(f"  %mp{id} = call ptr {probe}(ptr %v{a}, ptr %mk{id})")
		}

		lines.append(f"  %mfp{id} = extractvalue \{ ptr, ptr \} %v{cl}, 0")
		lines.append(f"  %mep_raw{id} = extractvalue \{ ptr, ptr \} %v{cl}, 1")
		lines.append(f"  %mepi{id} = ptrtoint ptr %mep_raw{id} to i64")
		lines.append(f"  %mepm{id} = and i64 %mepi{id}, -2")
		lines.append(f"  %mep{id} = inttoptr i64 %mepm{id} to ptr")
		lines.append(f"  %mh{id} = icmp ne ptr %mp{id}, null")
		lines.append(f"  br i1 %mh{id}, label %mu_hit{id}, label %mu_miss{id}")
		lines.append(f"mu_hit{id}:")
		lines.append(f"  %mo{id} = load {vty}, ptr %mp{id}")
		lines.append(f"  %mn{id} = call {vty} %mfp{id}(ptr %mep{id}, {vty} %mo{id})")
		lines.append(f"  store {vty} %mn{id}, ptr %mp{id}")

		// `initial` is always evaluated and handed over: a present key does not use it.
		if type_needs_drop(module, vt) {
			lines.append(f"  %mi{id} = alloca {vty}")
			lines.append(f"  store {vty} %v{iv}, ptr %mi{id}")
			lines.append(f"  call void @msrt_slot_drop(ptr {vd}, ptr %mi{id})")
		}

		lines.append(f"  br label %mu_done{id}")
		lines.append(f"mu_miss{id}:")
		lines.append(f"  %mm{id} = call {vty} %mfp{id}(ptr %mep{id}, {vty} %v{iv})")
		lines.append(f"  %mv{id} = alloca {vty}")
		lines.append(f"  store {vty} %mm{id}, ptr %mv{id}")

		// The key is the caller's: the entry holds a copy.
		var stored = f"%mk{id}"

		if type_needs_drop(module, kt) {
			lines.append(f"  %mc{id} = alloca {kty}")
			lines.append(
				f"  call void @msrt_slot_copy(ptr {kd}, ptr %mk{id}, ptr %mc{id})"
			)
			stored = f"%mc{id}"
		}

		lines.append(
			f"  call void @msrt_map_add(ptr %v{a}, ptr {kd}, ptr {vd}, ptr {stored}, ptr %mv{id})"
		)
		lines.append(f"  br label %mu_done{id}")
		lines.append(f"mu_done{id}:")
		return true
	}

	if op == MOP_MAP_SET {
		mi := map_or_set_idx(f.tys[a.to_int()])
		kt := module.map_keys[mi]
		vt := module.map_vals[mi]
		kty := llvm_ty_ctx(ctx, module, kt)
		vty := llvm_ty_ctx(ctx, module, vt)
		kd := ctx_type_desc_sym(ctx, module, kt)
		vd := ctx_type_desc_sym(ctx, module, vt)
		ex := b.to_int()
		kv := f.extra[ex]
		vv := f.extra[ex + 1]
		lines.append(f"  %mk{id} = alloca {kty}")
		lines.append(f"  store {kty} %v{kv}, ptr %mk{id}")
		lines.append(f"  %mv{id} = alloca {vty}")
		lines.append(f"  store {vty} %v{vv}, ptr %mv{id}")

		if ty != MIR_TY_VOID {
			lines.append(f"  %tk{id} = alloca %MsList")
			lines.append(
				f"  call void @msrt_map_add_take(ptr %v{a}, ptr {kd}, ptr {vd}, ptr %mk{id}, ptr %mv{id}, ptr %tk{id})"
			)
			lines.append(f"  %v{id} = load %MsList, ptr %tk{id}")
			return true
		}

		lines.append(
			f"  call void @msrt_map_add(ptr %v{a}, ptr {kd}, ptr {vd}, ptr %mk{id}, ptr %mv{id})"
		)
		return true
	}

	if op == MOP_MAP_GET {
		mi := map_or_set_idx(f.tys[a.to_int()])
		kt := module.map_keys[mi]
		vt := module.map_vals[mi]
		kty := llvm_ty_ctx(ctx, module, kt)
		vty := llvm_ty_ctx(ctx, module, vt)
		oty := llvm_ty_ctx(ctx, module, ty)
		kd := ctx_type_desc_sym(ctx, module, kt)
		vd := ctx_type_desc_sym(ctx, module, vt)
		lines.append(f"  %ma{id} = alloca %MsMap")
		lines.append(f"  store %MsMap %v{a}, ptr %ma{id}")

		probe := probe_sym(module, f.tys[a.to_int()])
		lines.append(f"  %mk{id} = alloca {kty}")
		lines.append(f"  store {kty} %v{b}, ptr %mk{id}")

		if probe.is_empty() {
			lines.append(
				f"  %mq{id} = call ptr @msrt_map_get_ptr(ptr %ma{id}, ptr {kd}, ptr {vd}, ptr %mk{id})"
			)
		} else {
			lines.append(f"  %mq{id} = call ptr {probe}(ptr %ma{id}, ptr %mk{id})")
		}

		lines.append(f"  %mb{id} = icmp ne ptr %mq{id}, null")

		found_from := f"%mq{id}"
		lines.append(f"  %mr{id} = alloca {oty}")
		lines.append(f"  br i1 %mb{id}, label %mg_hit{id}, label %mg_miss{id}")
		lines.append(f"mg_hit{id}:")
		lines.append(f"  %mv{id} = load {vty}, ptr {found_from}")

		if vt == ty {
			lines.append(f"  store {oty} %mv{id}, ptr %mr{id}")
		} else {
			emit_some(ctx, module, ty, vty, f"%mv{id}", f"%m1_{id}", lines)
			lines.append(f"  store {oty} %m1_{id}, ptr %mr{id}")
		}

		lines.append(f"  br label %mg_done{id}")
		lines.append(f"mg_miss{id}:")
		lines.append(f"  store {oty} zeroinitializer, ptr %mr{id}")
		lines.append(f"  br label %mg_done{id}")
		lines.append(f"mg_done{id}:")
		lines.append(f"  %v{id} = load {oty}, ptr %mr{id}")
		return true
	}

	if op == MOP_MAP_CONTAINS {
		mi := map_or_set_idx(f.tys[a.to_int()])
		kt := module.map_keys[mi]
		vt := module.map_vals[mi]
		kty := llvm_ty_ctx(ctx, module, kt)
		kd := ctx_type_desc_sym(ctx, module, kt)
		vd := ctx_type_desc_sym(ctx, module, vt)
		lines.append(f"  %ma{id} = alloca %MsMap")
		lines.append(f"  store %MsMap %v{a}, ptr %ma{id}")

		probe := probe_sym(module, f.tys[a.to_int()])
		lines.append(f"  %mk{id} = alloca {kty}")
		lines.append(f"  store {kty} %v{b}, ptr %mk{id}")

		if not probe.is_empty() {
			lines.append(f"  %mc{id} = call ptr {probe}(ptr %ma{id}, ptr %mk{id})")
			lines.append(f"  %v{id} = icmp ne ptr %mc{id}, null")
			return true
		}

		lines.append(
			f"  %mc{id} = call i8 @msrt_map_contains(ptr %ma{id}, ptr {kd}, ptr {vd}, ptr %mk{id})"
		)
		lines.append(f"  %v{id} = icmp ne i8 %mc{id}, 0")
		return true
	}

	if op == MOP_MAP_CLEAR {
		mi := map_or_set_idx(f.tys[a.to_int()])
		kd := ctx_type_desc_sym(ctx, module, module.map_keys[mi])
		vd := ctx_type_desc_sym(ctx, module, module.map_vals[mi])

		if ty != MIR_TY_VOID {
			lines.append(f"  %tk{id} = alloca %MsList")
			lines.append(
				f"  call void @msrt_map_clear_take(ptr %v{a}, ptr {kd}, ptr {vd}, ptr %tk{id})"
			)
			lines.append(f"  %v{id} = load %MsList, ptr %tk{id}")
			return true
		}

		lines.append(f"  call void @msrt_map_clear(ptr %v{a}, ptr {kd}, ptr {vd})")
		return true
	}

	if op == MOP_MAP_REMOVE {
		mi := map_or_set_idx(f.tys[a.to_int()])
		kt := module.map_keys[mi]
		kty := llvm_ty_ctx(ctx, module, kt)
		kd := ctx_type_desc_sym(ctx, module, kt)
		vd := ctx_type_desc_sym(ctx, module, module.map_vals[mi])
		lines.append(f"  %mk{id} = alloca {kty}")
		lines.append(f"  store {kty} %v{b}, ptr %mk{id}")

		if ty != MIR_TY_VOID {
			lines.append(f"  %tk{id} = alloca %MsList")
			lines.append(
				f"  call void @msrt_map_remove_take(ptr %v{a}, ptr {kd}, ptr {vd}, ptr %mk{id}, ptr %tk{id})"
			)
			lines.append(f"  %v{id} = load %MsList, ptr %tk{id}")
			return true
		}

		lines.append(
			f"  call void @msrt_map_remove(ptr %v{a}, ptr {kd}, ptr {vd}, ptr %mk{id})"
		)
		return true
	}

	if op == MOP_MAP_CLONE {
		mi := map_or_set_idx(ty)
		kd := ctx_type_desc_sym(ctx, module, module.map_keys[mi])
		vd := ctx_type_desc_sym(ctx, module, module.map_vals[mi])
		lines.append(f"  %ma{id} = alloca %MsMap")
		lines.append(f"  store %MsMap %v{a}, ptr %ma{id}")
		lines.append(f"  %mo{id} = alloca %MsMap")
		lines.append(
			f"  call void @msrt_map_copy(ptr %ma{id}, ptr {kd}, ptr {vd}, ptr %mo{id})"
		)
		lines.append(f"  %v{id} = load %MsMap, ptr %mo{id}")
		return true
	}

	if op == MOP_MAP_KEYS or op == MOP_MAP_VALUES {
		mi := map_or_set_idx(f.tys[a.to_int()])
		kd := ctx_type_desc_sym(ctx, module, module.map_keys[mi])
		vd := ctx_type_desc_sym(ctx, module, module.map_vals[mi])
		sym := if op == MOP_MAP_KEYS { "msrt_map_keys" } else { "msrt_map_values" }
		lines.append(f"  %ma{id} = alloca %MsMap")
		lines.append(f"  store %MsMap %v{a}, ptr %ma{id}")
		lines.append(f"  %lo{id} = alloca %MsList")
		lines.append(
			f"  call void @{sym}(ptr %ma{id}, ptr {kd}, ptr {vd}, ptr %lo{id})"
		)
		lines.append(f"  %v{id} = load %MsList, ptr %lo{id}")
		return true
	}

	return false
}

// `String.scalar_at`: an in-range ASCII byte is read in line; the runtime answers the rest
// and posts the fault of an offset that starts no scalar when no default is written.
fn emit_scalar_at(
	ctx &EmitCtx, module &MirModule, f &MirFunc, id, a, b UInt32,
	var lines &List[String]
) Void {
	ex := b.to_int()
	off_id := f.extra[ex]
	def_id := f.extra[ex + 1]
	has_id := f.extra[ex + 2]

	// An offset inside the text whose byte is ASCII is that byte, read in line (as
	// C's `scalar_at_inline`); any other offset, a multibyte scalar, an offset out
	// of range or a default to answer goes to the runtime. A string's bytes are in
	// its words when it is inline, else behind its pointer.
	o := f"%v{off_id}"
	lines.append(f"  %at{id} = extractvalue %MsString %v{a}, 1")
	lines.append(f"  %ak{id} = lshr i64 %at{id}, 62")
	lines.append(f"  %ai{id} = icmp eq i64 %ak{id}, 1")
	lines.append(f"  %as{id} = lshr i64 %at{id}, 56")
	lines.append(f"  %an{id} = and i64 %as{id}, 15")
	lines.append(f"  %ao{id} = and i64 %at{id}, 2147483647")
	lines.append(f"  %al{id} = select i1 %ai{id}, i64 %an{id}, i64 %ao{id}")
	lines.append(f"  %aok{id} = icmp ult i64 {o}, %al{id}")
	lines.append(f"  br i1 %aok{id}, label %sa_probe{id}, label %sa_slow{id}")
	lines.append(f"sa_probe{id}:")
	lines.append(f"  %ap{id} = extractvalue %MsString %v{a}, 0")
	lines.append(f"  %aw{id} = ptrtoint ptr %ap{id} to i64")
	lines.append(f"  %ab{id} = mul i64 {o}, 8")
	lines.append(f"  %ax{id} = icmp ult i64 {o}, 8")
	lines.append(f"  %ac{id} = lshr i64 %aw{id}, %ab{id}")
	lines.append(f"  %ah{id} = and i64 %at{id}, 72057594037927935")
	lines.append(f"  br i1 %ai{id}, label %sa_in{id}, label %sa_heap{id}")
	lines.append(f"sa_in{id}:")
	lines.append(f"  %ad{id} = sub i64 {o}, 8")
	lines.append(f"  %ae{id} = mul i64 %ad{id}, 8")
	lines.append(f"  %af{id} = select i1 %ax{id}, i64 0, i64 %ae{id}")
	lines.append(f"  %ag{id} = lshr i64 %ah{id}, %af{id}")
	lines.append(f"  %ay{id} = select i1 %ax{id}, i64 %ac{id}, i64 %ag{id}")
	lines.append(f"  br label %sa_join{id}")
	lines.append(f"sa_heap{id}:")
	lines.append(f"  %aq{id} = getelementptr i8, ptr %ap{id}, i64 {o}")
	lines.append(f"  %az{id} = load i8, ptr %aq{id}")
	lines.append(f"  %aza{id} = zext i8 %az{id} to i64")
	lines.append(f"  br label %sa_join{id}")
	lines.append(f"sa_join{id}:")
	lines.append(
		f"  %ar{id} = phi i64 [ %ay{id}, %sa_in{id} ], [ %aza{id}, %sa_heap{id} ]"
	)
	lines.append(f"  %abyte{id} = and i64 %ar{id}, 255")
	lines.append(f"  %aascii{id} = icmp ult i64 %abyte{id}, 128")
	lines.append(f"  br i1 %aascii{id}, label %sa_done{id}, label %sa_slow{id}")
	lines.append(f"sa_slow{id}:")
	lines.append(f"  %sa{id} = alloca %MsString")
	lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
	lines.append(f"  %ahd{id} = icmp ne i64 %v{has_id}, 0")
	lines.append(f"  %ahz{id} = zext i1 %ahd{id} to i8")
	lines.append(
		f"  %acall{id} = call i64 @msrt_string_scalar_at(ptr %sa{id}, i64 %v{off_id}, i8 %ahz{id}, i64 %v{def_id})"
	)

	// Without a default the runtime posts a fault; leave at once like a failed index.
	lines.append(f"  %aub{id} = load i8, ptr %ubp")
	lines.append(f"  %auf{id} = icmp ne i8 %aub{id}, 0")
	lines.append(f"  br i1 %auf{id}, label %sa_leave{id}, label %sa_done{id}")
	lines.append(f"sa_leave{id}:")
	lines.append(leave_text(ctx, module, f))
	lines.append(f"sa_done{id}:")
	lines.append(
		f"  %v{id} = phi i64 [ %abyte{id}, %sa_join{id} ], [ %acall{id}, %sa_slow{id} ]"
	)
}

fn emit_iface_box_op(
	ctx &EmitCtx, module &MirModule, f &MirFunc, op UInt8, ty, id, a, b UInt32,
	var lines &List[String]
) Bool {
	if op == MOP_IFACE_BOX {
		cty_id := f.tys[a.to_int()]
		cty_s := llvm_ty_ctx(ctx, module, cty_id)
		lines.append(
			f"  %isz{id} = ptrtoint ptr getelementptr ({cty_s}, ptr null, i32 1) to i64"
		)
		lines.append(f"  %ibx{id} = call ptr @{alloc_fn(module)}(i64 %isz{id})")
		lines.append(f"  store {cty_s} %v{a}, ptr %ibx{id}")
		lines.append(
			f"  %if0_{id} = insertvalue \{ ptr, ptr \} zeroinitializer, ptr %ibx{id}, 0"
		)
		lines.append(
			f"  %v{id} = insertvalue \{ ptr, ptr \} %if0_{id}, ptr {ctx_vtable_sym(ctx, module, cty_id, b)}, 1"
		)
		return true
	}

	if op == MOP_IFACE_IS {
		scrut_ty := f.tys[a.to_int()]
		isid := scrut_ty - MIR_TY_STRUCT_BASE
		boxed := if ctx.has_boxed_index {
			ctx.boxed_ifaces.contains(b.to_int() * 4294967296 + isid.to_int())
		} else {
			has_boxed_vtable(module, b, isid)
		}

		if boxed {
			lines.append(f"  %iiv_{id} = extractvalue \{ ptr, ptr \} %v{a}, 1")
			lines.append(f"  %iii_{id} = ptrtoint ptr %iiv_{id} to i64")
			lines.append(f"  %iim_{id} = and i64 %iii_{id}, -2")
			lines.append(f"  %iip_{id} = inttoptr i64 %iim_{id} to ptr")
			lines.append(
				f"  %v{id} = icmp eq ptr %iip_{id}, {ctx_vtable_sym(ctx, module, b, isid)}"
			)
		} else {
			lines.append(f"  %v{id} = add i1 false, false")
		}

		return true
	}

	if op == MOP_IFACE_UNBOX {
		cty_s := llvm_ty_ctx(ctx, module, ty)
		lines.append(f"  %iud_{id} = extractvalue \{ ptr, ptr \} %v{a}, 0")
		lines.append(f"  %v{id} = load {cty_s}, ptr %iud_{id}")
		return true
	}

	if op == MOP_IFACE_TO_STRING {
		isid := b.to_int()
		nm := module.structs[isid].iface_methods.length()
		lines.append(f"  %itd_{id} = extractvalue \{ ptr, ptr \} %v{a}, 0")
		lines.append(f"  %itv_{id} = extractvalue \{ ptr, ptr \} %v{a}, 1")
		lines.append(f"  %iti_{id} = ptrtoint ptr %itv_{id} to i64")
		lines.append(f"  %itm_{id} = and i64 %iti_{id}, -2")
		lines.append(f"  %itp_{id} = inttoptr i64 %itm_{id} to ptr")
		lines.append(
			f"  %its_{id} = getelementptr inbounds ptr, ptr %itp_{id}, i64 {nm + 3}"
		)
		lines.append(f"  %itf_{id} = load ptr, ptr %its_{id}")
		lines.append(f"  %v{id} = call %MsString %itf_{id}(ptr %itd_{id})")
		return true
	}

	if op == MOP_IFACE_BORROW {
		lines.append(f"  %ibd_{id} = extractvalue \{ ptr, ptr \} %v{a}, 0")
		lines.append(f"  %ibv_{id} = extractvalue \{ ptr, ptr \} %v{a}, 1")
		lines.append(f"  %ibi_{id} = ptrtoint ptr %ibv_{id} to i64")
		lines.append(f"  %ibt_{id} = or i64 %ibi_{id}, 1")
		lines.append(f"  %ibp_{id} = inttoptr i64 %ibt_{id} to ptr")
		lines.append(
			f"  %ib0_{id} = insertvalue \{ ptr, ptr \} zeroinitializer, ptr %ibd_{id}, 0"
		)
		lines.append(
			f"  %v{id} = insertvalue \{ ptr, ptr \} %ib0_{id}, ptr %ibp_{id}, 1"
		)
		return true
	}

	if op == MOP_IFACE_OWN {
		isid := (ty - MIR_TY_STRUCT_BASE).to_int()
		nm := module.structs[isid].iface_methods.length()
		lines.append(f"  %iod_{id} = extractvalue \{ ptr, ptr \} %v{a}, 0")
		lines.append(f"  %iov_{id} = extractvalue \{ ptr, ptr \} %v{a}, 1")
		lines.append(f"  %ioi_{id} = ptrtoint ptr %iov_{id} to i64")
		lines.append(f"  %iom_{id} = and i64 %ioi_{id}, -2")
		lines.append(f"  %iop_{id} = inttoptr i64 %iom_{id} to ptr")
		lines.append(
			f"  %ios_{id} = getelementptr inbounds ptr, ptr %iop_{id}, i64 {nm + 2}"
		)
		lines.append(f"  %iof_{id} = load ptr, ptr %ios_{id}")
		lines.append(f"  %ior_{id} = call i64 %iof_{id}(ptr %iod_{id})")
		lines.append(f"  %ion_{id} = inttoptr i64 %ior_{id} to ptr")
		lines.append(f"  %iot_{id} = or i64 %iom_{id}, 1")
		lines.append(f"  %iovb_{id} = inttoptr i64 %iot_{id} to ptr")
		lines.append(
			f"  %io0_{id} = insertvalue \{ ptr, ptr \} zeroinitializer, ptr %ion_{id}, 0"
		)
		lines.append(
			f"  %v{id} = insertvalue \{ ptr, ptr \} %io0_{id}, ptr %iovb_{id}, 1"
		)
		return true
	}

	if op == MOP_IFACE_SLOT_DROP {
		isid := b.to_int()
		nm := module.structs[isid].iface_methods.length()
		lines.append(f"  %isd_{id} = load \{ ptr, ptr \}, ptr %v{a}")
		lines.append(f"  %idp_{id} = extractvalue \{ ptr, ptr \} %isd_{id}, 0")
		lines.append(f"  %idv_{id} = extractvalue \{ ptr, ptr \} %isd_{id}, 1")
		lines.append(f"  %idn_{id} = icmp ne ptr %idp_{id}, null")
		lines.append(f"  br i1 %idn_{id}, label %id_go_{id}, label %id_done_{id}")
		lines.append(f"id_go_{id}:")
		lines.append(f"  %idi_{id} = ptrtoint ptr %idv_{id} to i64")
		lines.append(f"  %idb_{id} = and i64 %idi_{id}, 1")
		lines.append(f"  %ido_{id} = icmp eq i64 %idb_{id}, 0")
		lines.append(f"  br i1 %ido_{id}, label %id_own_{id}, label %id_bor_{id}")
		lines.append(f"id_own_{id}:")
		lines.append(
			f"  %ids_{id} = getelementptr inbounds ptr, ptr %idv_{id}, i64 {nm}"
		)
		lines.append(f"  %idf_{id} = load ptr, ptr %ids_{id}")
		lines.append(f"  call void %idf_{id}(ptr %idp_{id})")
		lines.append(f"  br label %id_done_{id}")
		lines.append(f"id_bor_{id}:")
		lines.append(f"  call void @{free_fn(module)}(ptr %idp_{id})")
		lines.append(f"  br label %id_done_{id}")
		lines.append(f"id_done_{id}:")
		return true
	}

	if op == MOP_IFACE_SLOT_COPY {
		isid := (ty - MIR_TY_STRUCT_BASE).to_int()
		nm := module.structs[isid].iface_methods.length()
		lines.append(f"  %icv_{id} = load \{ ptr, ptr \}, ptr %v{a}")
		lines.append(f"  %icd_{id} = extractvalue \{ ptr, ptr \} %icv_{id}, 0")
		lines.append(f"  %icvt_{id} = extractvalue \{ ptr, ptr \} %icv_{id}, 1")
		lines.append(f"  %icn_{id} = icmp ne ptr %icd_{id}, null")
		lines.append(f"  br i1 %icn_{id}, label %ic_go_{id}, label %ic_null_{id}")
		lines.append(f"ic_null_{id}:")
		lines.append(f"  store \{ ptr, ptr \} %icv_{id}, ptr %v{b}")
		lines.append(f"  br label %ic_done_{id}")
		lines.append(f"ic_go_{id}:")
		lines.append(f"  %ici_{id} = ptrtoint ptr %icvt_{id} to i64")
		lines.append(f"  %icm_{id} = and i64 %ici_{id}, -2")
		lines.append(f"  %icp_{id} = inttoptr i64 %icm_{id} to ptr")
		lines.append(f"  %icb_{id} = and i64 %ici_{id}, 1")
		lines.append(f"  %ico_{id} = icmp eq i64 %icb_{id}, 0")
		lines.append(f"  %icsi_{id} = select i1 %ico_{id}, i64 {nm + 1}, i64 {nm + 2}")
		lines.append(
			f"  %ics_{id} = getelementptr inbounds ptr, ptr %icp_{id}, i64 %icsi_{id}"
		)
		lines.append(f"  %icf_{id} = load ptr, ptr %ics_{id}")
		lines.append(f"  %icr_{id} = call i64 %icf_{id}(ptr %icd_{id})")
		lines.append(f"  %icnd_{id} = inttoptr i64 %icr_{id} to ptr")
		lines.append(
			f"  %ic0_{id} = insertvalue \{ ptr, ptr \} zeroinitializer, ptr %icnd_{id}, 0"
		)
		lines.append(
			f"  %ic1_{id} = insertvalue \{ ptr, ptr \} %ic0_{id}, ptr %icvt_{id}, 1"
		)
		lines.append(f"  store \{ ptr, ptr \} %ic1_{id}, ptr %v{b}")
		lines.append(f"  br label %ic_done_{id}")
		lines.append(f"ic_done_{id}:")
		return true
	}

	if op == MOP_CLOSURE_SLOT_DROP {
		lines.append(f"  %cse_{id} = getelementptr i8, ptr %v{a}, i64 8")
		lines.append(f"  %csp_{id} = load ptr, ptr %cse_{id}")
		lines.append(f"  %csi_{id} = ptrtoint ptr %csp_{id} to i64")
		lines.append(f"  %csb_{id} = and i64 %csi_{id}, 1")
		lines.append(f"  %csh_{id} = icmp ne i64 %csb_{id}, 0")
		lines.append(f"  br i1 %csh_{id}, label %cs_drop_{id}, label %cs_done_{id}")
		lines.append(f"cs_drop_{id}:")
		lines.append(f"  %cso_{id} = sub i64 %csi_{id}, 17")
		lines.append(f"  %csop_{id} = inttoptr i64 %cso_{id} to ptr")

		if module.uses_runtime {
			lines.append(f"  call void @msrt_obj_drop(ptr %csop_{id})")
		} else {
			lines.append(f"  %csdfp_{id} = getelementptr i8, ptr %csop_{id}, i64 8")
			lines.append(f"  %csdf_{id} = load ptr, ptr %csdfp_{id}")
			lines.append(f"  call void %csdf_{id}(ptr %csop_{id})")
		}

		// The slot is left empty so that a second drop of it (a loop variable dropped
		// at the end of each pass and again when the loop ends) frees nothing.
		lines.append(f"  store ptr null, ptr %cse_{id}")
		lines.append(f"  br label %cs_done_{id}")
		lines.append(f"cs_done_{id}:")
		return true
	}

	if op == MOP_BOX_FREE {
		lines.append(f"  call void @{free_fn(module)}(ptr %v{a})")
		return true
	}

	if op == MOP_LIST_FREE_RAW {
		lines.append(f"  call void @msrt_list_free_raw(ptr %v{a})")
		return true
	}

	if op == MOP_BOX_COPY_DEEP or op == MOP_BOX_COPY_SHALLOW {
		cty_s := llvm_ty_ctx(ctx, module, b)
		lines.append(
			f"  %bcs_{id} = ptrtoint ptr getelementptr ({cty_s}, ptr null, i32 1) to i64"
		)
		lines.append(f"  %bcz_{id} = icmp eq i64 %bcs_{id}, 0")
		lines.append(f"  %bcm_{id} = select i1 %bcz_{id}, i64 1, i64 %bcs_{id}")
		lines.append(f"  %bcp_{id} = call ptr @{alloc_fn(module)}(i64 %bcm_{id})")

		if (
			op == MOP_BOX_COPY_DEEP and type_needs_drop(module, b)
			and module.uses_runtime
		) {
			lines.append(
				f"  call void @msrt_slot_copy(ptr {ctx_type_desc_sym(ctx, module, b)}, ptr %v{a}, ptr %bcp_{id})"
			)
		} else {
			lines.append(f"  %bcv_{id} = load {cty_s}, ptr %v{a}")
			lines.append(f"  store {cty_s} %bcv_{id}, ptr %bcp_{id}")
		}

		lines.append(f"  %v{id} = ptrtoint ptr %bcp_{id} to i64")
		return true
	}

	if op == MOP_ENV_CLONE {
		ety_s := llvm_ty_ctx(ctx, module, b)
		lines.append(
			f"  %ecs_{id} = ptrtoint ptr getelementptr ({ety_s}, ptr null, i32 1) to i64"
		)
		lines.append(f"  %ect_{id} = add i64 %ecs_{id}, 16")
		lines.append(f"  %ecn_{id} = call ptr @{alloc_fn(module)}(i64 %ect_{id})")
		lines.append(f"  %ecc_{id} = load ptr, ptr %v{a}")
		lines.append(f"  store ptr %ecc_{id}, ptr %ecn_{id}")
		lines.append(f"  %ecds_{id} = getelementptr i8, ptr %v{a}, i64 8")
		lines.append(f"  %ecd_{id} = load ptr, ptr %ecds_{id}")
		lines.append(f"  %ecdd_{id} = getelementptr i8, ptr %ecn_{id}, i64 8")
		lines.append(f"  store ptr %ecd_{id}, ptr %ecdd_{id}")
		lines.append(f"  %ecsp_{id} = getelementptr i8, ptr %v{a}, i64 16")
		lines.append(f"  %ecdp_{id} = getelementptr i8, ptr %ecn_{id}, i64 16")

		if type_needs_drop(module, b) and module.uses_runtime {
			lines.append(
				f"  call void @msrt_slot_copy(ptr {ctx_type_desc_sym(ctx, module, b)}, ptr %ecsp_{id}, ptr %ecdp_{id})"
			)
		} else {
			lines.append(f"  %ecv_{id} = load {ety_s}, ptr %ecsp_{id}")
			lines.append(f"  store {ety_s} %ecv_{id}, ptr %ecdp_{id}")
		}

		lines.append(f"  %v{id} = ptrtoint ptr %ecn_{id} to i64")
		return true
	}

	if op == MOP_ENV_PAYLOAD {
		ety_s := llvm_ty_ctx(ctx, module, ty)
		lines.append(f"  %epp_{id} = getelementptr i8, ptr %v{a}, i64 16")
		lines.append(f"  %v{id} = load {ety_s}, ptr %epp_{id}")
		return true
	}

	if op == MOP_IFACE_CALL {
		ex := b.to_int()
		midx := f.extra[ex]
		fid := f.extra[ex + 1]
		argc := f.extra[ex + 2].to_int()
		mf := module.funcs[fid.to_int()]
		rty_s := llvm_ty_ctx(ctx, module, mf.ret_type)
		lines.append(f"  %id_{id} = extractvalue \{ ptr, ptr \} %v{a}, 0")
		lines.append(f"  %iv_raw_{id} = extractvalue \{ ptr, ptr \} %v{a}, 1")
		lines.append(f"  %ivi_{id} = ptrtoint ptr %iv_raw_{id} to i64")
		lines.append(f"  %ivm_{id} = and i64 %ivi_{id}, -2")
		lines.append(f"  %iv_{id} = inttoptr i64 %ivm_{id} to ptr")
		lines.append(
			f"  %is_{id} = getelementptr inbounds ptr, ptr %iv_{id}, i64 {midx}"
		)
		lines.append(f"  %ifn_{id} = load ptr, ptr %is_{id}")

		var cargs = [f"ptr %id_{id}"]

		for ai in 0..argc {
			av := f.extra[ex + 3 + ai]
			is_var := (
				(1 + ai) < mf.param_is_var.length().to_int_wrapping()
				and mf.param_is_var[1 + ai]
			)
			p_ty := llvm_ty_ctx(ctx, module, mf.local_types[1 + ai])
			a_ty := llvm_ty_ctx(ctx, module, f.tys[av.to_int()])

			if is_var {
				cargs.append(f"ptr %v{av}")
			} else if p_ty == a_ty {
				cargs.append(f"{p_ty} %v{av}")
			} else {
				cargs.append(f"{p_ty} zeroinitializer")
			}
		}

		if mf.ret_type == MIR_TY_VOID {
			lines.append(f"  call void %ifn_{id}({cargs.join(", ")})")
		} else {
			lines.append(f"  %v{id} = call {rty_s} %ifn_{id}({cargs.join(", ")})")
		}

		return true
	}

	return false
}

fn emit_scalar_enum_res_op(
	ctx &EmitCtx, module &MirModule, f &MirFunc, f_idx Int, op UInt8, ty, id, a,
	b UInt32, var lines &List[String]
) Bool {
	if op == MOP_INT_TO_U32 {
		lines.append(f"  %u_ok{id} = icmp ule i64 %v{a}, 4294967295")
		lines.append(f"  %u_tr{id} = trunc i64 %v{a} to i32")
		lines.append(
			f"  %u0_{id} = insertvalue \{ i1, i32 \} zeroinitializer, i1 %u_ok{id}, 0"
		)
		lines.append(f"  %v{id} = insertvalue \{ i1, i32 \} %u0_{id}, i32 %u_tr{id}, 1")
		return true
	}

	if op == MOP_ICONST {
		ity := llvm_ty_ctx(ctx, module, ty)

		if (
			mir_is_bytes(ty) or ty == MIR_TY_STRING or ty == 15
			or ty >= MIR_TY_STRUCT_BASE
		) {
			lines.append(f"  %v{id} = freeze {ity} zeroinitializer")
		} else if ty == MIR_TY_FLOAT32 or ty == MIR_TY_FLOAT64 {
			lines.append(f"  %v{id} = fadd {ity} 0.0, 0.0")
		} else {
			lines.append(f"  %v{id} = add {ity} 0, {f.ints[a.to_int()]}")
		}

		return true
	}

	if op == MOP_BCONST {
		lines.append(f"  %v{id} = add i1 0, {a}")
		return true
	}

	if op == MOP_CAST {
		src_ty := f.tys[a.to_int()]
		s_llvm := llvm_ty_ctx(ctx, module, src_ty)
		d_llvm := llvm_ty_ctx(ctx, module, ty)

		if s_llvm == d_llvm {
			lines.append(f"  %v{id} = freeze {d_llvm} %v{a}")
			return true
		}

		src_f := src_ty == MIR_TY_FLOAT32 or src_ty == MIR_TY_FLOAT64
		dst_f := ty == MIR_TY_FLOAT32 or ty == MIR_TY_FLOAT64

		if src_ty == MIR_TY_BOOL and not dst_f {
			lines.append(f"  %v{id} = zext i1 %v{a} to {d_llvm}")
			return true
		}

		if src_f and dst_f {
			if src_ty == ty {
				lines.append(f"  %v{id} = fadd {d_llvm} 0.0, %v{a}")
			} else if src_ty == MIR_TY_FLOAT32 {
				lines.append(f"  %v{id} = fpext float %v{a} to double")
			} else {
				lines.append(f"  %v{id} = fptrunc double %v{a} to float")
			}

			return true
		}

		if src_f {
			fop := if is_unsigned(ty) { "fptoui" } else { "fptosi" }
			lines.append(f"  %v{id} = {fop} {s_llvm} %v{a} to {d_llvm}")
			return true
		}

		if dst_f {
			fop := if is_unsigned(src_ty) { "uitofp" } else { "sitofp" }
			lines.append(f"  %v{id} = {fop} {s_llvm} %v{a} to {d_llvm}")
			return true
		}

		src_bits := int_bits(src_ty)
		dst_bits := int_bits(ty)

		if src_bits == dst_bits {
			lines.append(f"  %v{id} = add {d_llvm} 0, %v{a}")
		} else if src_bits < dst_bits {
			ext := if is_unsigned(src_ty) { "zext" } else { "sext" }
			lines.append(f"  %v{id} = {ext} {s_llvm} %v{a} to {d_llvm}")
		} else {
			lines.append(f"  %v{id} = trunc {s_llvm} %v{a} to {d_llvm}")
		}

		return true
	}

	if op == MOP_NULL {
		oty := llvm_ty_ctx(ctx, module, ty)

		if is_boxed_opt(module, ty) {
			lines.append(f"  %v{id} = select i1 true, ptr null, ptr null")
			return true
		}

		lines.append(f"  %v{id} = insertvalue {oty} zeroinitializer, i1 false, 0")
		return true
	}

	if op == MOP_NULLABLE_WRAP {
		ity := llvm_ty_ctx(ctx, module, f.tys[a.to_int()])
		emit_some(ctx, module, ty, ity, f"%v{a}", f"%v{id}", lines)
		return true
	}

	if op == MOP_IS_NOT_NULL {
		oty := llvm_ty_ctx(ctx, module, f.tys[a.to_int()])

		if is_boxed_opt(module, f.tys[a.to_int()]) {
			lines.append(f"  %v{id} = icmp ne ptr %v{a}, null")
			return true
		}

		lines.append(f"  %v{id} = extractvalue {oty} %v{a}, 0")
		return true
	}

	if op == MOP_NULLABLE_UNWRAP {
		oty := llvm_ty_ctx(ctx, module, f.tys[a.to_int()])

		if is_boxed_opt(module, f.tys[a.to_int()]) {
			lines.append(f"  %v{id} = load {llvm_ty_ctx(ctx, module, ty)}, ptr %v{a}")
			return true
		}

		lines.append(f"  %v{id} = extractvalue {oty} %v{a}, 1")
		return true
	}

	if op == MOP_ENUM_INIT {
		en := module.enums[a.to_int()]
		ety := f"%enum.{ctx_enum_name(ctx, module, a.to_int())}"
		ex := b.to_int()
		tag_idx := f.extra[ex]
		argc := f.extra[ex + 1].to_int()
		base_off := en.case_flat_offsets[tag_idx.to_int()].to_int()

		// A boxed enum is built in a heap block and its value is the pointer; a case
		// without fields is one static block, so building it allocates nothing.
		if en.boxed and argc == 0 {
			lines.append(
				f"  %v{id} = getelementptr i8, ptr {ctx_enum_unit_sym(ctx, a.to_int(), tag_idx.to_int())}, i64 0"
			)
			return true
		}

		if en.boxed {
			offs := boxed_field_offsets(module, en)
			size := boxed_case_size(module, en, tag_idx.to_int())
			lines.append(f"  %v{id} = call ptr @{alloc_fn(module)}(i64 {size})")
			lines.append(f"  store i64 {tag_idx}, ptr %v{id}")

			for fi in 0..argc {
				flat_i := base_off + fi
				fty := llvm_ty_ctx(ctx, module, en.flat_field_types[flat_i])
				lines.append(
					f"  %ei_{id}_p{fi} = getelementptr i8, ptr %v{id}, i64 {offs[flat_i]}"
				)
				lines.append(
					f"  store {fty} %v{f.extra[ex + 2 + fi]}, ptr %ei_{id}_p{fi}"
				)
			}

			return true
		}

		if argc == 0 {
			lines.append(
				f"  %v{id} = insertvalue {ety} zeroinitializer, i64 {tag_idx}, 0"
			)
			return true
		}

		lines.append(
			f"  %ei_{id}_t = insertvalue {ety} zeroinitializer, i64 {tag_idx}, 0"
		)

		var cur = f"%ei_{id}_t"
		var fi = 0

		while fi < argc {
			val_id := f.extra[ex + 2 + fi]
			flat_i := base_off + fi
			fty := llvm_ty_ctx(ctx, module, en.flat_field_types[flat_i])
			dst := if fi + 1 == argc { f"%ei_{id}_agg" } else { f"%ei_{id}_{fi}" }
			lines.append(
				f"  {dst} = insertvalue {ety} {cur}, {fty} %v{val_id}, {flat_i + 1}"
			)
			cur = dst
			fi += 1
		}

		lines.append(
			f"  %v{id} = select i1 true, {ety} %ei_{id}_agg, {ety} %ei_{id}_agg"
		)
		return true
	}

	if op == MOP_ENUM_TAG {
		if is_boxed_enum(module, f.tys[a.to_int()]) {
			en_name := ctx_enum_name(
				ctx, module, (f.tys[a.to_int()] - MIR_TY_ENUM_BASE).to_int()
			)
			lines.append(
				f"  %etp_{id} = getelementptr %enum.{en_name}, ptr %v{a}, i32 0, i32 0"
			)
			lines.append(f"  %et_{id} = load i64, ptr %etp_{id}")
		} else {
			ety := llvm_ty_ctx(ctx, module, f.tys[a.to_int()])
			lines.append(f"  %et_{id} = extractvalue {ety} %v{a}, 0")
		}

		if ty == MIR_TY_INT32 or ty == MIR_TY_UINT32 {
			lines.append(f"  %v{id} = trunc i64 %et_{id} to i32")
		} else {
			lines.append(f"  %v{id} = add i64 %et_{id}, 0")
		}

		return true
	}

	if op == MOP_ENUM_FIELD {
		if is_boxed_enum(module, f.tys[a.to_int()]) {
			en := module.enums[(f.tys[a.to_int()] - MIR_TY_ENUM_BASE).to_int()]
			off := boxed_field_offsets(module, en)[b.to_int()]
			lines.append(f"  %efp_{id} = getelementptr i8, ptr %v{a}, i64 {off}")
			lines.append(
				f"  %v{id} = load {llvm_ty_ctx(ctx, module, ty)}, ptr %efp_{id}"
			)
		} else {
			ety := llvm_ty_ctx(ctx, module, f.tys[a.to_int()])
			lines.append(f"  %v{id} = extractvalue {ety} %v{a}, {b.to_int() + 1}")
		}

		return true
	}

	if op == MOP_RES_OK {
		rty := llvm_ty_ctx(ctx, module, ty)

		if (
			a == MIR_NONE or mir_result_ok(module, ty) == MIR_TY_VOID
			or f.tys[a.to_int()] == MIR_TY_VOID
		) {
			lines.append(f"  %v{id} = insertvalue {rty} zeroinitializer, i1 true, 0")
			return true
		}

		ok_t := llvm_ty_ctx(ctx, module, f.tys[a.to_int()])
		lines.append(f"  %ro_{id} = insertvalue {rty} zeroinitializer, i1 true, 0")
		lines.append(f"  %v{id} = insertvalue {rty} %ro_{id}, {ok_t} %v{a}, 1")
		return true
	}

	if op == MOP_RES_ERR {
		rty := llvm_ty_ctx(ctx, module, ty)

		if not mir_is_result(ty) {
			aty := llvm_ty_ctx(ctx, module, f.tys[a.to_int()])

			if aty == rty {
				lines.append(f"  %v{id} = select i1 true, {rty} %v{a}, {rty} %v{a}")
			} else {
				lines.append(f"  %v{id} = freeze {rty} zeroinitializer")
			}

			return true
		}

		err_id := mir_result_err(module, ty)
		err_t := if err_id == MIR_TY_VOID {
			"i8"
		} else if err_id == 0 {
			"%MsString"
		} else {
			llvm_ty_ctx(ctx, module, err_id)
		}
		lines.append(f"  %re_{id} = insertvalue {rty} zeroinitializer, i1 false, 0")

		if a == MIR_NONE or err_id == MIR_TY_VOID {
			lines.append(f"  %v{id} = select i1 true, {rty} %re_{id}, {rty} %re_{id}")
		} else {
			lines.append(f"  %v{id} = insertvalue {rty} %re_{id}, {err_t} %v{a}, 2")
		}

		return true
	}

	if op == MOP_RES_IS_OK {
		rty := llvm_ty_ctx(ctx, module, f.tys[a.to_int()])
		lines.append(f"  %v{id} = extractvalue {rty} %v{a}, 0")
		return true
	}

	if op == MOP_RES_UNWRAP_OK {
		rty := llvm_ty_ctx(ctx, module, f.tys[a.to_int()])
		lines.append(f"  %v{id} = extractvalue {rty} %v{a}, 1")
		return true
	}

	if op == MOP_RES_UNWRAP_ERR {
		rty := llvm_ty_ctx(ctx, module, f.tys[a.to_int()])
		lines.append(f"  %v{id} = extractvalue {rty} %v{a}, 2")
		return true
	}

	if op == MOP_SCONST {
		s := f.strings[a.to_int()]
		raw := s.view_bytes()

		// Up to 15 bytes are the value itself (the runtime's inline form: the bytes in
		// both words, the length in bits 56 to 59), so comparing one with a short slice
		// is a word compare.
		if raw.length() <= 15 {
			var low = 0
			var high = 0
			var scale = 1

			for bi in 0..raw.length().to_int_wrapping() {
				byte := raw.get(bi.to_uint64_wrapping()).to_int()

				// The top byte of the low word is signed in an `i64` constant.
				weight := if bi == 7 and byte >= 128 { byte - 256 } else { byte }

				if bi < 8 {
					low += weight * scale
				} else {
					high += byte * scale
				}

				scale = if bi == 7 { 1 } else { scale * 256 }
			}

			tag := (
				(
					4611686018427387904 + raw.length() * 72057594037927936
				).to_int_wrapping()
				+ high
			)
			lines.append(
				f"  %s0_{id} = insertvalue %MsString undef, ptr inttoptr (i64 {low} to ptr), 0"
			)
			lines.append(f"  %v{id} = insertvalue %MsString %s0_{id}, i64 {tag}, 1")
			return true
		}

		tagged := STATIC_STR_TAG + raw.length().to_int_wrapping()
		lines.append(
			f"  %s0_{id} = insertvalue %MsString undef, ptr @.str.{f_idx}.{a}, 0"
		)
		lines.append(f"  %v{id} = insertvalue %MsString %s0_{id}, i64 {tagged}, 1")
		return true
	}

	return false
}

fn emit_struct_local_op(
	ctx &EmitCtx, module &MirModule, f &MirFunc, f_idx Int, op UInt8, ty, id, a,
	b UInt32, var lines &List[String]
) Bool {
	if op == MOP_STRUCT_INIT {
		st := module.structs[a.to_int()]
		sty := f"%struct.{ctx_struct_name(ctx, module, a.to_int())}"
		ex := b.to_int()
		fc := f.extra[ex].to_int()
		var cur = "undef"
		var fi = 0

		while fi < fc {
			val_id := f.extra[ex + 1 + fi]
			fty := if fi < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[
				fi
			] {
				"ptr"
			} else {
				field_ty(ctx, module, st.field_types[fi])
			}
			dst := if fi + 1 == fc { f"%v{id}" } else { f"%si_{id}_{fi}" }
			fval := if st.field_types[fi] == MIR_TY_VOID { "0" } else { f"%v{val_id}" }
			lines.append(f"  {dst} = insertvalue {sty} {cur}, {fty} {fval}, {fi}")
			cur = dst
			fi += 1
		}

		if fc == 0 {
			lines.append(f"  %v{id} = freeze {sty} zeroinitializer")
		}
		return true
	}

	if op == MOP_FIELD_GET {
		if ty == MIR_TY_VOID { return true }

		sty := llvm_ty_ctx(ctx, module, f.tys[a.to_int()])
		lines.append(f"  %v{id} = extractvalue {sty} %v{a}, {b}")
		return true
	}

	if op == MOP_FIELD_SET {
		lid := a.to_int()
		sty := llvm_ty_ctx(ctx, module, f.local_types[lid])
		ex := b.to_int()
		fidx := f.extra[ex]
		val_id := f.extra[ex + 1]
		if f.tys[val_id.to_int()] == MIR_TY_VOID { return true }

		fty := llvm_ty_ctx(ctx, module, f.tys[val_id.to_int()])
		var base_ptr = f"%l{a}"

		if lid < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[lid] {
			lines.append(f"  %lp{id} = load ptr, ptr %l{a}")
			base_ptr = f"%lp{id}"
		}

		lines.append(
			f"  %fp{id} = getelementptr inbounds {sty}, ptr {base_ptr}, i32 0, i32 {fidx}"
		)
		lines.append(f"  store {fty} %v{val_id}, ptr %fp{id}")
		return true
	}

	if op == MOP_PRINT_STR {
		lines.append(f"  %ps{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %ps{id}")

		if b != 0 {
			lines.append(f"  %pe{id} = alloca %MsString")
			lines.append(f"  store %MsString %v{b}, ptr %pe{id}")
			lines.append(
				f"  call void @msrt_io_write_stdout_end(ptr %ps{id}, ptr %pe{id})"
			)
		} else {
			lines.append(
				f"  call void @msrt_io_write_stdout_end(ptr %ps{id}, ptr @.ms_nl)"
			)
		}

		return true
	}

	if op == MOP_PRINT_INT {
		aty := f.tys[a.to_int()]
		abits := int_bits(aty)
		val_ref := if abits < 64 { f"%px{id}" } else { f"%v{a}" }

		if abits < 64 {
			ext := if is_unsigned(aty) { "zext" } else { "sext" }
			lines.append(f"  %px{id} = {ext} i{abits} %v{a} to i64")
		}

		sym := if aty == MIR_TY_UINT64 { "msrt_uint_to_string" } else { "msrt_int_to_string" }
		lines.append(f"  %pi{id} = alloca %MsString")
		lines.append(f"  call void @{sym}(i64 {val_ref}, ptr %pi{id})")
		lines.append(f"  call void @msrt_io_write_stdout_end(ptr %pi{id}, ptr @.ms_nl)")
		return true
	}

	if op == MOP_LOCAL_LOAD {
		if ty == MIR_TY_VOID { return true }

		lid := a.to_int()
		lty := llvm_ty_ctx(ctx, module, f.local_types[lid])

		if lid < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[lid] {
			lines.append(f"  %lp{id} = load ptr, ptr %l{a}")
			lines.append(f"  %v{id} = load {lty}, ptr %lp{id}")
		} else {
			lines.append(f"  %v{id} = load {lty}, ptr %l{a}")
		}

		return true
	}

	if op == MOP_LOCAL_ADDR {
		lid := a.to_int()

		if lid < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[lid] {
			lines.append(f"  %v{id} = load ptr, ptr %l{a}")
		} else {
			lines.append(f"  %v{id} = getelementptr i8, ptr %l{a}, i64 0")
		}

		return true
	}

	if op == MOP_LOCAL_STORE {
		if b == MIR_NONE or f.tys[b.to_int()] == MIR_TY_VOID { return true }

		lid := a.to_int()
		lty := llvm_ty_ctx(ctx, module, f.local_types[lid])
		vty := llvm_ty_ctx(ctx, module, f.tys[b.to_int()])
		if vty != lty { return true }

		if lid < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[lid] {
			if is_borrowed_field_get(module, f, b) {
				lines.append(f"  store ptr %v{b}, ptr %l{a}")
			} else {
				lines.append(f"  %lp{id} = load ptr, ptr %l{a}")
				lines.append(f"  store {lty} %v{b}, ptr %lp{id}")
			}

			return true
		}

		if is_borrowed_field_get(module, f, b) {
			lines.append(f"  %ld{id} = load {lty}, ptr %v{b}")
			lines.append(f"  store {lty} %ld{id}, ptr %l{a}")
		} else {
			lines.append(f"  store {lty} %v{b}, ptr %l{a}")
		}

		return true
	}

	if op == MOP_DROP {
		if not type_needs_drop(module, ty) { return true }

		if b != MIR_NONE {
			lines.append(f"  %df{id} = load i1, ptr %l{b}")
			lines.append(f"  br i1 %df{id}, label %dr{id}, label %dd{id}")
			lines.append(f"dr{id}:")
			lines.append(f"  store i1 0, ptr %l{b}")
			emit_drop_slot(ctx, module, ty, f"%l{a}", f"d{id}", lines)
			lines.append(f"  br label %dd{id}")
			lines.append(f"dd{id}:")
		} else {
			emit_drop_slot(ctx, module, ty, f"%l{a}", f"d{id}", lines)
		}

		return true
	}

	if op == MOP_NEG_CHK {
		ity := llvm_ty_ctx(ctx, module, ty)

		if ty == MIR_TY_FLOAT32 or ty == MIR_TY_FLOAT64 {
			lines.append(f"  %v{id} = fneg {ity} %v{a}")
			return true
		}

		lines.append(
			f"  %ov{id} = call \{ {ity}, i1 \} @llvm.ssub.with.overflow.{ity}({ity} 0, {ity} %v{a})"
		)
		lines.append(f"  %v{id} = extractvalue \{ {ity}, i1 \} %ov{id}, 0")
		lines.append(f"  %of{id} = extractvalue \{ {ity}, i1 \} %ov{id}, 1")
		lines.append(f"  br i1 %of{id}, label %trap{id}, label %ok{id}")
		lines.append(f"trap{id}:")

		if module.uses_runtime {
			ffn := if int_bits(ty) == 64 and not is_unsigned(ty) {
				"msrt_post_int_overflow"
			} else {
				"msrt_post_int_range"
			}
			lines.append(f"  notail call void @{ffn}() nomerge")
			lines.append(leave_text(ctx, module, f))
		} else {
			lines.append(f"  call void @exit(i32 {MS_EXIT_ABORT})")
			lines.append("  unreachable")
		}

		lines.append(f"ok{id}:")
		return true
	}

	if op == MOP_NOT {
		lines.append(f"  %v{id} = xor i1 %v{a}, true")
		return true
	}

	if op == MOP_LIST_CONST_VIEW {
		n := f.list_consts[a.to_int()].length()
		lines.append(
			f"  %lv0_{id} = insertvalue %MsList undef, ptr @.lc.{f_idx}.{a}, 0"
		)
		lines.append(f"  %lv1_{id} = insertvalue %MsList %lv0_{id}, i64 {n}, 1")
		lines.append(f"  %v{id} = insertvalue %MsList %lv1_{id}, i64 0, 2")
		return true
	}

	if op == MOP_FCONST {
		if ty == MIR_TY_FLOAT32 {
			bits := float32_literal_bits(f.strings[a.to_int()])
			lines.append(f"  %v{id} = bitcast i32 {bits} to float")
		} else {
			s := llvm_float_text(f.strings[a.to_int()])
			lines.append(f"  %v{id} = fadd double 0.0, {s}")
		}

		return true
	}

	if op == MOP_FLOAT_TO_STR {
		aty := f.tys[a.to_int()]
		lines.append(f"  %fs{id} = alloca %MsString")

		if aty == MIR_TY_FLOAT32 {
			lines.append(f"  %fe{id} = fpext float %v{a} to double")
			lines.append(
				f"  call void @msrt_float32_to_string(double %fe{id}, ptr %fs{id})"
			)
		} else {
			lines.append(
				f"  call void @msrt_float_to_string(double %v{a}, ptr %fs{id})"
			)
		}

		lines.append(f"  %v{id} = load %MsString, ptr %fs{id}")
		return true
	}

	if op == MOP_STACK_LOW {
		// The limit is the word at the end of the stack's region, which is aligned to
		// its size, so one mask of the frame address finds it. The empty asm hides the
		// frame address's low bits from the compiler.
		lines.append(
			f"  %lc{id} = add i64 %frg, {MS_STACK_REGION - MS_STACK_CELL_LIMIT}"
		)
		lines.append(f"  %lp{id} = inttoptr i64 %lc{id} to ptr")
		lines.append(f"  %lv{id} = load i64, ptr %lp{id}")
		lines.append(f"  %lm{id} = add i64 %lv{id}, {a}")
		lines.append(f"  %v{id} = icmp ult i64 %fsp, %lm{id}")
		return true
	}

	if op == MOP_UNWINDING {
		lines.append(f"  %ubb{id} = load i8, ptr %ubp")
		lines.append(f"  %v{id} = icmp ne i8 %ubb{id}, 0")
		return true
	}

	if op == MOP_TASK_GROW {
		lines.append(f"  %gf{id} = extractvalue \{ ptr, ptr \} %v{a}, 0")
		lines.append(f"  %ge_raw{id} = extractvalue \{ ptr, ptr \} %v{a}, 1")
		lines.append(f"  %gei{id} = ptrtoint ptr %ge_raw{id} to i64")
		lines.append(f"  %gem{id} = and i64 %gei{id}, -2")
		lines.append(f"  %ge{id} = inttoptr i64 %gem{id} to ptr")
		lines.append(f"  call void @msrt_task_grow(ptr %gf{id}, ptr %ge{id})")
		return true
	}

	return false
}

fn emit_closure_arith_op(
	ctx &EmitCtx, module &MirModule, f &MirFunc, op UInt8, ty, id, a, b UInt32,
	var lines &List[String]
) Bool {
	if op == MOP_CLOSURE {
		fn_sym := ctx_fn_sym(ctx, module, a.to_int())

		// The bare code address of a function (a `c_fn` entry), not a closure.
		if ty == MIR_TY_INT {
			lines.append(f"  %v{id} = ptrtoint ptr {fn_sym} to i64")
			return true
		}

		if b == MIR_NONE {
			lines.append(
				f"  %c0_{id} = insertvalue \{ ptr, ptr \} undef, ptr {fn_sym}, 0"
			)
			lines.append(f"  %v{id} = insertvalue \{ ptr, ptr \} %c0_{id}, ptr null, 1")
		} else if (
			f.ops[b.to_int()] == MOP_LOCAL_ADDR or f.ops[b.to_int()] == MOP_FIELD_ADDR
			or f.ops[b.to_int()] == MOP_LIST_ELEM_ADDR
			or f.ops[b.to_int()] == MOP_MAP_ELEM_ADDR
		) {
			lines.append(
				f"  %c0_{id} = insertvalue \{ ptr, ptr \} undef, ptr {fn_sym}, 0"
			)
			lines.append(
				f"  %v{id} = insertvalue \{ ptr, ptr \} %c0_{id}, ptr %v{b}, 1"
			)
		} else {
			env_tid := f.tys[b.to_int()]
			env_ty := llvm_ty_ctx(ctx, module, env_tid)
			clone_name := f"__env_clone_{env_tid}"
			clone_sym := if ctx_has_mir_func(ctx, module, clone_name) {
				ctx_fn_sym_by_name(ctx, clone_name)
			} else {
				"null"
			}
			drop_name := f"__env_drop_{env_tid}"
			drop_sym := if ctx_has_mir_func(ctx, module, drop_name) {
				ctx_fn_sym_by_name(ctx, drop_name)
			} else {
				"null"
			}
			lines.append(f"  %cs_{id} = getelementptr {env_ty}, ptr null, i32 1")
			lines.append(f"  %csz0_{id} = ptrtoint ptr %cs_{id} to i64")
			lines.append(f"  %csz_{id} = add i64 %csz0_{id}, 16")
			lines.append(f"  %cobj_{id} = call ptr @{alloc_fn(module)}(i64 %csz_{id})")
			lines.append(f"  store ptr {clone_sym}, ptr %cobj_{id}")
			lines.append(f"  %cd_{id} = getelementptr i8, ptr %cobj_{id}, i64 8")
			lines.append(f"  store ptr {drop_sym}, ptr %cd_{id}")
			lines.append(f"  %cp_{id} = getelementptr i8, ptr %cobj_{id}, i64 16")
			lines.append(f"  store {env_ty} %v{b}, ptr %cp_{id}")
			lines.append(f"  %cpi_{id} = ptrtoint ptr %cp_{id} to i64")
			lines.append(f"  %cpt_{id} = or i64 %cpi_{id}, 1")
			lines.append(f"  %cpp_{id} = inttoptr i64 %cpt_{id} to ptr")
			lines.append(
				f"  %c0_{id} = insertvalue \{ ptr, ptr \} undef, ptr {fn_sym}, 0"
			)
			lines.append(
				f"  %v{id} = insertvalue \{ ptr, ptr \} %c0_{id}, ptr %cpp_{id}, 1"
			)
		}

		return true
	}

	if op == MOP_CLOSURE_BORROW {
		free_sym := if ctx_has_mir_func(ctx, module, "__env_free") {
			ctx_fn_sym_by_name(ctx, "__env_free")
		} else {
			"null"
		}
		lines.append(f"  %cbp_{id} = extractvalue \{ ptr, ptr \} %v{a}, 1")
		lines.append(f"  %cbi_{id} = ptrtoint ptr %cbp_{id} to i64")
		lines.append(f"  %cbb_{id} = and i64 %cbi_{id}, 1")
		lines.append(f"  %cbh_{id} = icmp ne i64 %cbb_{id}, 0")
		lines.append(f"  br i1 %cbh_{id}, label %cb_set_{id}, label %cb_done_{id}")
		lines.append(f"cb_set_{id}:")
		lines.append(f"  %cbc_{id} = sub i64 %cbi_{id}, 17")
		lines.append(f"  %cbcp_{id} = inttoptr i64 %cbc_{id} to ptr")
		lines.append(f"  store ptr null, ptr %cbcp_{id}")
		lines.append(f"  %cbd_{id} = sub i64 %cbi_{id}, 9")
		lines.append(f"  %cbdp_{id} = inttoptr i64 %cbd_{id} to ptr")
		lines.append(f"  store ptr {free_sym}, ptr %cbdp_{id}")
		lines.append(f"  br label %cb_done_{id}")
		lines.append(f"cb_done_{id}:")
		lines.append(f"  %v{id} = insertvalue \{ ptr, ptr \} %v{a}, ptr %cbp_{id}, 1")
		return true
	}

	if op == MOP_INDIRECT_CALL {
		lines.append(f"  %fp_{id} = extractvalue \{ ptr, ptr \} %v{a}, 0")
		lines.append(f"  %ep_raw_{id} = extractvalue \{ ptr, ptr \} %v{a}, 1")
		lines.append(f"  %epi_{id} = ptrtoint ptr %ep_raw_{id} to i64")
		lines.append(f"  %epm_{id} = and i64 %epi_{id}, -2")
		lines.append(f"  %ep_{id} = inttoptr i64 %epm_{id} to ptr")

		ex := b.to_int()
		argc := f.extra[ex].to_int()
		var cargs = [f"ptr %ep_{id}"]

		for k in 0..argc {
			av := f.extra[ex + 1 + k]
			av_op := f.ops[av.to_int()]

			if (
				av_op == MOP_LOCAL_ADDR or av_op == MOP_FIELD_ADDR
				or av_op == MOP_LIST_ELEM_ADDR or av_op == MOP_MAP_ELEM_ADDR
			) {
				cargs.append(f"ptr %v{av}")
			} else if f.tys[av.to_int()] == MIR_TY_VOID {
				cargs.append("i8 0")
			} else {
				cargs.append(f"{llvm_ty_ctx(ctx, module, f.tys[av.to_int()])} %v{av}")
			}
		}

		if ty == MIR_TY_VOID {
			lines.append(f"  call void %fp_{id}({cargs.join(", ")})")
		} else {
			lines.append(
				f"  %v{id} = call {llvm_ty_ctx(ctx, module, ty)} %fp_{id}({cargs.join(", ")})"
			)
		}

		return true
	}

	if is_scalar_binop(op) or is_scalar_unop(op) {
		emit_scalar_op(id, op, a, b, lines)
		return true
	}

	if op == MOP_ADD {
		lines.append(f"  %v{id} = add nsw {llvm_ty_ctx(ctx, module, ty)} %v{a}, %v{b}")
		return true
	}

	if op == MOP_SUB {
		lines.append(f"  %v{id} = sub nsw {llvm_ty_ctx(ctx, module, ty)} %v{a}, %v{b}")
		return true
	}

	if op == MOP_MUL {
		lines.append(f"  %v{id} = mul nsw {llvm_ty_ctx(ctx, module, ty)} %v{a}, %v{b}")
		return true
	}

	if op == MOP_ADD_CHK {
		if ty == MIR_TY_FLOAT32 or ty == MIR_TY_FLOAT64 {
			lines.append(f"  %v{id} = fadd {llvm_ty_ctx(ctx, module, ty)} %v{a}, %v{b}")
			return true
		}

		emit_checked_binop(
			module.uses_runtime, leave_text(ctx, module, f), "add", ty, id, a, b, lines
		)
		return true
	}

	if op == MOP_SUB_CHK {
		if ty == MIR_TY_FLOAT32 or ty == MIR_TY_FLOAT64 {
			lines.append(f"  %v{id} = fsub {llvm_ty_ctx(ctx, module, ty)} %v{a}, %v{b}")
			return true
		}

		emit_checked_binop(
			module.uses_runtime, leave_text(ctx, module, f), "sub", ty, id, a, b, lines
		)
		return true
	}

	if op == MOP_MUL_CHK {
		if ty == MIR_TY_FLOAT32 or ty == MIR_TY_FLOAT64 {
			lines.append(f"  %v{id} = fmul {llvm_ty_ctx(ctx, module, ty)} %v{a}, %v{b}")
			return true
		}

		emit_checked_binop(
			module.uses_runtime, leave_text(ctx, module, f), "mul", ty, id, a, b, lines
		)
		return true
	}

	if op == MOP_DIV_CHK or op == MOP_MOD_CHK {
		ity := llvm_ty_ctx(ctx, module, ty)

		if ty == MIR_TY_FLOAT32 or ty == MIR_TY_FLOAT64 {
			fop := if op == MOP_DIV_CHK { "fdiv" } else { "frem" }
			lines.append(f"  %v{id} = {fop} {ity} %v{a}, %v{b}")
			return true
		}

		lines.append(f"  %dz{id} = icmp eq {ity} %v{b}, 0")
		lines.append(f"  br i1 %dz{id}, label %trap{id}, label %ok{id}")
		lines.append(f"trap{id}:")

		if module.uses_runtime {
			fn_dz := if op == MOP_DIV_CHK {
				"msrt_post_div_zero"
			} else {
				"msrt_post_rem_zero"
			}
			lines.append(f"  notail call void @{fn_dz}() nomerge")
			lines.append(leave_text(ctx, module, f))
		} else {
			lines.append(f"  call void @exit(i32 {MS_EXIT_ABORT})")
			lines.append("  unreachable")
		}

		lines.append(f"ok{id}:")

		if is_unsigned(ty) {
			inst := if op == MOP_DIV_CHK { "udiv" } else { "urem" }
			lines.append(f"  %v{id} = {inst} {ity} %v{a}, %v{b}")
			return true
		}

		// A signed divisor of -1 needs care: `MIN / -1` does not fit and `MIN % -1`
		// traps in the hardware, though the remainder is defined as 0.
		lines.append(f"  %m1_{id} = icmp eq {ity} %v{b}, -1")

		if op == MOP_MOD_CHK {
			lines.append(f"  %rd_{id} = select i1 %m1_{id}, {ity} 1, {ity} %v{b}")
			lines.append(f"  %rr_{id} = srem {ity} %v{a}, %rd_{id}")
			lines.append(f"  %v{id} = select i1 %m1_{id}, {ity} 0, {ity} %rr_{id}")
			return true
		}

		bits := int_bits(ty)
		min_v := if bits == 64 {
			"-9223372036854775808"
		} else if bits == 32 {
			"-2147483648"
		} else if bits == 16 {
			"-32768"
		} else {
			"-128"
		}
		lines.append(f"  %mn_{id} = icmp eq {ity} %v{a}, {min_v}")
		lines.append(f"  %ov_{id} = and i1 %m1_{id}, %mn_{id}")
		lines.append(f"  br i1 %ov_{id}, label %ovf{id}, label %dv{id}")
		lines.append(f"ovf{id}:")

		if module.uses_runtime {
			if bits == 64 {
				lines.append(f"  %wa_{id} = add i64 %v{a}, 0")
				lines.append(f"  %wb_{id} = add i64 %v{b}, 0")
			} else {
				lines.append(f"  %wa_{id} = sext {ity} %v{a} to i64")
				lines.append(f"  %wb_{id} = sext {ity} %v{b} to i64")
			}

			lines.append(
				f"  notail call void @msrt_post_div_overflow(i64 %wa_{id}, i64 %wb_{id}) nomerge"
			)
			lines.append(leave_text(ctx, module, f))
		} else {
			lines.append(f"  call void @exit(i32 {MS_EXIT_ABORT})")
			lines.append("  unreachable")
		}

		lines.append(f"dv{id}:")
		lines.append(f"  %v{id} = sdiv {ity} %v{a}, %v{b}")
		return true
	}

	if op == MOP_AND {
		lines.append(f"  %v{id} = and i1 %v{a}, %v{b}")
		return true
	}

	if op == MOP_OR {
		lines.append(f"  %v{id} = or i1 %v{a}, %v{b}")
		return true
	}

	return false
}

// How a call names `callee`: `@symbol`, or for a C variadic function its type (the
// declared parameters, then `...`) before the symbol.
fn callee_symbol_ref(
	ctx &EmitCtx, module &MirModule, callee &MirFunc, kinds &List[Int], symbol &String
) String {
	if not callee.variadic { return f"@{symbol}" }

	var types = extern_param_types(ctx, module, callee, kinds, callee.nfixed)
	types.append("...")
	return f"({types.join(", ")}) @{symbol}"
}

fn emit_call_op(
	ctx &EmitCtx, module &MirModule, f &MirFunc, ty, id, a, b UInt32,
	var lines &List[String], next_is_unwind Bool
) Void {
	callee := module.funcs[a.to_int()]
	ex := b.to_int()
	var argc = f.extra[ex].to_int()

	// A call through a `CFn`: the first argument is the address, the rest are C's.
	if callee.c_indirect {
		c_args := (1..argc).map(c_ai => f.extra[ex + 1 + c_ai])
		lines.append(f"  %cfp{id} = inttoptr i64 %v{f.extra[ex + 1]} to ptr")
		emit_c_call(ctx, module, callee, f"%cfp{id}", c_args, id, ty, lines)
		return
	}

	if callee.is_extern and c_sig_needed(module, callee) {
		c_args := (0..argc).map(c_ai => f.extra[ex + 1 + c_ai])
		emit_c_call(ctx, module, callee, f"@{callee.name}", c_args, id, ty, lines)
		return
	}

	if callee.is_extern {
		var arg_strs = List[String]()
		var ai = 0

		// `json.parse` of the untyped value goes through the tree parser, which has
		// no `ignore_unknown_fields` operand.
		tree := (
			mir_is_result(ty) and native_symbol(callee.name) == "msstd_json_decode"
			and is_json_tree(module, mir_result_ok(module, ty))
		)
		kinds := described_kinds(
			module, if tree { "msstd_json_parse_tree" } else { callee.name.clone() }
		)
		limit := described_count(kinds, ty)
		var ki = 0
		var has_addressed = false
		var addressed = MIR_TY_VOID

		// The first collection operand: what an element, key or value descriptor
		// describes.
		var coll_ty = MIR_TY_VOID
		callee_name := if tree {
			"msstd_json_parse_tree"
		} else if kinds.is_empty() {
			callee.name.clone()
		} else {
			native_symbol(callee.name)
		}
		if tree { argc -= 1 }

		// A call of a C variadic function names its type: the declared parameters, then
		// `...`.
		callee_ref := callee_symbol_ref(ctx, module, callee, kinds, callee_name)

		while ai < argc {
			arg_id := f.extra[ex + 1 + ai]
			is_var := (
				ai < callee.param_is_var.length().to_int_wrapping()
				and callee.param_is_var[ai]
			)
			pty := if ai < callee.local_types.length().to_int_wrapping() {
				callee.local_types[ai]
			} else {
				f.tys[arg_id.to_int()]
			}

			while (
				ki < limit
				and (
					kinds[ki] == NS_VALUE_DESC or kinds[ki] == NS_SHAPE
					or is_collection_desc(kinds[ki])
				)
			) {
				arg_strs.append(
					if kinds[ki] == NS_SHAPE {
						f"ptr {ctx_shape_sym(ctx, module, shape_type_of(module, callee, ty))}"
					} else if is_collection_desc(kinds[ki]) {
						f"ptr {ctx_type_desc_sym(ctx, module, collection_desc_type(module, kinds[ki], coll_ty))}"
					} else {
						f"ptr {ctx_type_desc_sym(ctx, module, described_type(module, has_addressed, addressed, ty))}"
					}
				)
				ki += 1
			}

			if coll_ty == MIR_TY_VOID and is_collection_ty(pty) { coll_ty = pty }

			raw_record := is_raw_record(kinds, ki, limit, pty)
			span := kind_span(module, kinds, ki, limit, pty)
			by_address := (
				ki < limit and (kinds[ki] == NS_ADDR_MUT or kinds[ki] == NS_ADDR_IN)
			)
			ki += span

			if raw_record {
				st := module.structs[(pty - MIR_TY_STRUCT_BASE).to_int()]
				sty := llvm_ty_ctx(ctx, module, pty)

				for fi in 0..st.field_types.length().to_int_wrapping() {
					fty := st.field_types[fi]
					oty := llvm_ty_ctx(ctx, module, fty)
					lines.append(
						f"  %rf_{id}_{ai}_{fi} = extractvalue {sty} %v{arg_id}, {fi}"
					)
					lines.append(
						f"  %rh_{id}_{ai}_{fi} = extractvalue {oty} %rf_{id}_{ai}_{fi}, 0"
					)
					lines.append(
						f"  %rz_{id}_{ai}_{fi} = zext i1 %rh_{id}_{ai}_{fi} to i8"
					)
					lines.append(
						f"  %rv_{id}_{ai}_{fi} = extractvalue {oty} %rf_{id}_{ai}_{fi}, 1"
					)
					arg_strs.append(f"i8 %rz_{id}_{ai}_{fi}")

					inner := fty - MIR_TY_NULLABLE_BASE
					arg_strs.append(
						f"{llvm_ty_ctx(ctx, module, inner)} %rv_{id}_{ai}_{fi}"
					)
				}
			} else if (
				pty >= MIR_TY_FN_BASE and pty < MIR_TY_RESULT_BASE and not is_var
			) {
				cty := llvm_ty_ctx(ctx, module, pty)
				lines.append(f"  %nc_{id}_{ai} = call ptr @{alloc_fn(module)}(i64 40)")
				lines.append(f"  store ptr null, ptr %nc_{id}_{ai}")
				lines.append(
					f"  %ncd_{id}_{ai} = getelementptr i8, ptr %nc_{id}_{ai}, i64 8"
				)
				lines.append(
					f"  store ptr @.ms_native_closure_drop, ptr %ncd_{id}_{ai}"
				)
				lines.append(
					f"  %ncc_{id}_{ai} = getelementptr i8, ptr %nc_{id}_{ai}, i64 16"
				)
				lines.append(f"  store ptr @.ms_native_closure_run, ptr %ncc_{id}_{ai}")
				lines.append(
					f"  %ncp_{id}_{ai} = getelementptr i8, ptr %nc_{id}_{ai}, i64 24"
				)
				lines.append(f"  store {cty} %v{arg_id}, ptr %ncp_{id}_{ai}")
				arg_strs.append(f"ptr %nc_{id}_{ai}")
			} else if by_address and pty == MIR_TY_VOID {
				// A `Void` value has no bits; the native copies a word of zeros.
				lines.append(f"  %ea_{id}_{ai} = alloca i64")
				lines.append(f"  store i64 0, ptr %ea_{id}_{ai}")
				arg_strs.append(f"ptr %ea_{id}_{ai}")
				has_addressed = true
				addressed = pty
			} else if by_address {
				aty := llvm_ty_ctx(ctx, module, pty)
				lines.append(f"  %ea_{id}_{ai} = alloca {aty}")
				lines.append(f"  store {aty} %v{arg_id}, ptr %ea_{id}_{ai}")
				arg_strs.append(f"ptr %ea_{id}_{ai}")
				has_addressed = true
				addressed = pty
			} else if is_var {
				arg_strs.append(f"ptr %v{arg_id}")
			} else if is_word(module, pty) {
				lines.append(
					f"  %ew_{id}_{ai} = extractvalue {llvm_ty_ctx(ctx, module, pty)} %v{arg_id}, 0"
				)
				arg_strs.append(f"i64 %ew_{id}_{ai}")
			} else if is_unit_enum(module, pty) or is_int_record(module, pty) {
				lines.append(
					f"  %ee_{id}_{ai} = extractvalue {llvm_ty_ctx(ctx, module, pty)} %v{arg_id}, 0"
				)
				arg_strs.append(f"i64 %ee_{id}_{ai}")
			} else if is_extern_direct(pty) {
				if pty == MIR_TY_BOOL {
					lines.append(f"  %eb_{id}_{ai} = zext i1 %v{arg_id} to i8")
					arg_strs.append(f"i8{ext_attr(pty)} %eb_{id}_{ai}")
				} else {
					arg_strs.append(
						f"{llvm_ty_ctx(ctx, module, pty)}{ext_attr(pty)} %v{arg_id}"
					)
				}
			} else if pty >= MIR_TY_NULLABLE_BASE {
				inner_id := pty - MIR_TY_NULLABLE_BASE
				oty := llvm_ty_ctx(ctx, module, pty)
				lines.append(f"  %ehb_{id}_{ai} = extractvalue {oty} %v{arg_id}, 0")
				lines.append(f"  %ev_{id}_{ai} = extractvalue {oty} %v{arg_id}, 1")

				if inner_id >= MIR_TY_FN_BASE and inner_id < MIR_TY_RESULT_BASE {
					fn_idx := (inner_id - MIR_TY_FN_BASE).to_int()
					fargc := if fn_idx < module.fn_param_counts.length().to_int_wrapping() {
						module.fn_param_counts[fn_idx]
					} else {
						1
					}
					thunk := if fargc == 2 {
						"@.ms_native_closure_run_pair"
					} else if fargc == 4 {
						"@.ms_native_closure_run_entry"
					} else {
						"@.ms_native_closure_run"
					}
					cty := llvm_ty_ctx(ctx, module, inner_id)
					lines.append(f"  %nco_{id}_{ai} = alloca [40 x i8], align 8")
					lines.append(f"  store ptr null, ptr %nco_{id}_{ai}")
					lines.append(
						f"  %ncod_{id}_{ai} = getelementptr i8, ptr %nco_{id}_{ai}, i64 8"
					)
					lines.append(f"  store ptr null, ptr %ncod_{id}_{ai}")
					lines.append(
						f"  %ncoc_{id}_{ai} = getelementptr i8, ptr %nco_{id}_{ai}, i64 16"
					)
					lines.append(f"  store ptr {thunk}, ptr %ncoc_{id}_{ai}")
					lines.append(
						f"  %ncop_{id}_{ai} = getelementptr i8, ptr %nco_{id}_{ai}, i64 24"
					)
					lines.append(f"  store {cty} %ev_{id}_{ai}, ptr %ncop_{id}_{ai}")
					lines.append(
						f"  %ncos_{id}_{ai} = select i1 %ehb_{id}_{ai}, ptr %nco_{id}_{ai}, ptr null"
					)
					arg_strs.append(f"ptr %ncos_{id}_{ai}")
				} else {
					lines.append(f"  %eh_{id}_{ai} = zext i1 %ehb_{id}_{ai} to i8")
					arg_strs.append(f"i8 %eh_{id}_{ai}")

					if is_extern_direct(inner_id) {
						if inner_id == MIR_TY_BOOL {
							lines.append(
								f"  %evb_{id}_{ai} = zext i1 %ev_{id}_{ai} to i8"
							)
							arg_strs.append(f"i8 %evb_{id}_{ai}")
						} else {
							arg_strs.append(
								f"{llvm_ty_ctx(ctx, module, inner_id)} %ev_{id}_{ai}"
							)
						}
					} else if (
						is_int_record(module, inner_id)
						or is_unit_enum(module, inner_id)
					) {
						// A record of one `Int` (`Duration?`) passes that `Int`.
						lines.append(
							f"  %evw_{id}_{ai} = extractvalue {llvm_ty_ctx(ctx, module, inner_id)} %ev_{id}_{ai}, 0"
						)
						arg_strs.append(f"i64 %evw_{id}_{ai}")
					} else {
						ity := llvm_ty_ctx(ctx, module, inner_id)
						lines.append(f"  %eva_{id}_{ai} = alloca {ity}")
						lines.append(f"  store {ity} %ev_{id}_{ai}, ptr %eva_{id}_{ai}")
						arg_strs.append(f"ptr %eva_{id}_{ai}")
					}
				}
			} else {
				aty := llvm_ty_ctx(ctx, module, pty)
				lines.append(f"  %ea_{id}_{ai} = alloca {aty}")
				lines.append(f"  store {aty} %v{arg_id}, ptr %ea_{id}_{ai}")
				arg_strs.append(f"ptr %ea_{id}_{ai}")
			}

			ai += 1
		}

		while (
			ki < limit
			and (
				kinds[ki] == NS_VALUE_DESC or kinds[ki] == NS_SHAPE
				or kinds[ki] == NS_TREE_CTOR or is_collection_desc(kinds[ki])
			)
		) {
			arg_strs.append(
				if is_collection_desc(kinds[ki]) {
					f"ptr {ctx_type_desc_sym(ctx, module, collection_desc_type(module, kinds[ki], coll_ty))}"
				} else if kinds[ki] == NS_TREE_CTOR {
					f"ptr {ctx_tree_ctor_sym(ctx, module, mir_result_ok(module, ty))}"
				} else if kinds[ki] == NS_SHAPE {
					f"ptr {ctx_shape_sym(ctx, module, shape_type_of(module, callee, ty))}"
				} else {
					f"ptr {ctx_type_desc_sym(ctx, module, described_type(module, has_addressed, addressed, ty))}"
				}
			)
			ki += 1
		}

		if ty == MIR_TY_VOID {
			lines.append(f"  call void {callee_ref}({arg_strs.join(", ")})")
		} else if is_extern_direct(ty) {
			if ty == MIR_TY_BOOL {
				lines.append(
					f"  %er_{id} = call i8 {callee_ref}({arg_strs.join(", ")})"
				)
				lines.append(f"  %v{id} = icmp ne i8 %er_{id}, 0")
			} else {
				lines.append(
					f"  %v{id} = call {llvm_ty_ctx(ctx, module, ty)} {callee_ref}({arg_strs.join(", ")})"
				)
			}
		} else if is_word(module, ty) {
			lines.append(f"  %ew_{id} = call i64 {callee_ref}({arg_strs.join(", ")})")
			lines.append(
				f"  %v{id} = insertvalue {llvm_ty_ctx(ctx, module, ty)} undef, i64 %ew_{id}, 0"
			)
		} else if mir_is_result(ty) {
			ok_id := mir_result_ok(module, ty)
			err_id := mir_result_err(module, ty)

			// A native's failure is its status and its text; lowering builds the
			// `Error` from them.
			use_err_struct := (
				module.native_failure_ty != 0 and err_id == module.native_failure_ty
			)
			err_llty := if use_err_struct {
				llvm_ty_ctx(ctx, module, err_id)
			} else {
				"%MsString"
			}
			rty := llvm_ty_ctx(ctx, module, ty)
			lines.append(f"  %ee_{id} = alloca %MsString")
			lines.append(f"  store %MsString zeroinitializer, ptr %ee_{id}")

			if ok_id == MIR_TY_VOID {
				if result_has_out_slot(kinds) {
					lines.append(f"  %ev_out_{id} = alloca i8")
					arg_strs.append(f"ptr %ev_out_{id}")
				}

				arg_strs.append(f"ptr %ee_{id}")
				lines.append(
					f"  %eok_{id} = call i8 {callee_ref}({arg_strs.join(", ")})"
				)
				lines.append(f"  %eb_{id} = icmp eq i8 %eok_{id}, 0")
				lines.append(f"  %ev_{id} = load %MsString, ptr %ee_{id}")
				lines.append(
					f"  %e0_{id} = insertvalue {rty} zeroinitializer, i1 %eb_{id}, 0"
				)

				if use_err_struct {
					lines.append(
						f"  %ec0_{id} = insertvalue {err_llty} zeroinitializer, i8 %eok_{id}, 0"
					)
					lines.append(
						f"  %ec_{id} = insertvalue {err_llty} %ec0_{id}, %MsString %ev_{id}, 1"
					)
					lines.append(
						f"  %v{id} = insertvalue {rty} %e0_{id}, {err_llty} %ec_{id}, 2"
					)
				} else {
					lines.append(
						f"  %v{id} = insertvalue {rty} %e0_{id}, %MsString %ev_{id}, 2"
					)
				}
			} else if ok_id >= MIR_TY_NULLABLE_BASE {
				inner_id := ok_id - MIR_TY_NULLABLE_BASE
				inner_ty := llvm_ty_ctx(ctx, module, inner_id)
				ok_ty := llvm_ty_ctx(ctx, module, ok_id)
				lines.append(f"  %eo_{id} = alloca {inner_ty}")
				lines.append(f"  store {inner_ty} zeroinitializer, ptr %eo_{id}")
				arg_strs.append(f"ptr %eo_{id}")
				if not result_in_place(kinds) {
					arg_strs.append(f"ptr %ee_{id}")
				}
				lines.append(
					f"  %eok_{id} = call i8 {callee_ref}({arg_strs.join(", ")})"
				)
				lines.append(f"  %ez_{id} = icmp eq i8 %eok_{id}, 0")
				lines.append(f"  %en_{id} = icmp eq i8 %eok_{id}, 16")
				lines.append(f"  %eb_{id} = or i1 %ez_{id}, %en_{id}")
				lines.append(f"  %iv_{id} = load {inner_ty}, ptr %eo_{id}")
				lines.append(
					f"  %o0_{id} = insertvalue {ok_ty} zeroinitializer, i1 %ez_{id}, 0"
				)
				lines.append(
					f"  %ov_{id} = insertvalue {ok_ty} %o0_{id}, {inner_ty} %iv_{id}, 1"
				)
				lines.append(f"  %ev_{id} = load %MsString, ptr %ee_{id}")
				lines.append(
					f"  %e0_{id} = insertvalue {rty} zeroinitializer, i1 %eb_{id}, 0"
				)
				lines.append(
					f"  %e1_{id} = insertvalue {rty} %e0_{id}, {ok_ty} %ov_{id}, 1"
				)

				if use_err_struct {
					lines.append(
						f"  %ec0_{id} = insertvalue {err_llty} zeroinitializer, i8 %eok_{id}, 0"
					)
					lines.append(
						f"  %ec_{id} = insertvalue {err_llty} %ec0_{id}, %MsString %ev_{id}, 1"
					)
					lines.append(
						f"  %v{id} = insertvalue {rty} %e1_{id}, {err_llty} %ec_{id}, 2"
					)
				} else {
					lines.append(
						f"  %v{id} = insertvalue {rty} %e1_{id}, %MsString %ev_{id}, 2"
					)
				}
			} else {
				ok_ty := llvm_ty_ctx(ctx, module, ok_id)
				lines.append(f"  %eo_{id} = alloca {ok_ty}")
				lines.append(f"  store {ok_ty} zeroinitializer, ptr %eo_{id}")
				arg_strs.append(f"ptr %eo_{id}")
				if not result_in_place(kinds) {
					arg_strs.append(f"ptr %ee_{id}")
				}
				lines.append(
					f"  %eok_{id} = call i8 {callee_ref}({arg_strs.join(", ")})"
				)
				lines.append(f"  %eb_{id} = icmp eq i8 %eok_{id}, 0")
				lines.append(f"  %ov_{id} = load {ok_ty}, ptr %eo_{id}")
				lines.append(f"  %ev_{id} = load %MsString, ptr %ee_{id}")
				lines.append(
					f"  %e0_{id} = insertvalue {rty} zeroinitializer, i1 %eb_{id}, 0"
				)
				lines.append(
					f"  %e1_{id} = insertvalue {rty} %e0_{id}, {ok_ty} %ov_{id}, 1"
				)

				if use_err_struct {
					lines.append(
						f"  %ec0_{id} = insertvalue {err_llty} zeroinitializer, i8 %eok_{id}, 0"
					)
					lines.append(
						f"  %ec_{id} = insertvalue {err_llty} %ec0_{id}, %MsString %ev_{id}, 1"
					)
					lines.append(
						f"  %v{id} = insertvalue {rty} %e1_{id}, {err_llty} %ec_{id}, 2"
					)
				} else {
					lines.append(
						f"  %v{id} = insertvalue {rty} %e1_{id}, %MsString %ev_{id}, 2"
					)
				}
			}
		} else if ty >= MIR_TY_NULLABLE_BASE {
			inner_ty := llvm_ty_ctx(ctx, module, ty - MIR_TY_NULLABLE_BASE)
			oty := llvm_ty_ctx(ctx, module, ty)
			lines.append(f"  %eo_{id} = alloca {inner_ty}")
			lines.append(f"  store {inner_ty} zeroinitializer, ptr %eo_{id}")
			arg_strs.append(f"ptr %eo_{id}")
			lines.append(f"  %eok_{id} = call i8 {callee_ref}({arg_strs.join(", ")})")
			lines.append(f"  %eb_{id} = icmp ne i8 %eok_{id}, 0")
			lines.append(f"  %ev_{id} = load {inner_ty}, ptr %eo_{id}")
			lines.append(
				f"  %e0_{id} = insertvalue {oty} zeroinitializer, i1 %eb_{id}, 0"
			)
			lines.append(
				f"  %v{id} = insertvalue {oty} %e0_{id}, {inner_ty} %ev_{id}, 1"
			)
		} else {
			rty := llvm_ty_ctx(ctx, module, ty)
			lines.append(f"  %eo_{id} = alloca {rty}")
			lines.append(f"  store {rty} zeroinitializer, ptr %eo_{id}")
			arg_strs.append(f"ptr %eo_{id}")
			lines.append(f"  call void {callee_ref}({arg_strs.join(", ")})")
			lines.append(f"  %v{id} = load {rty}, ptr %eo_{id}")
		}

		return
	}

	var arg_strs = List[String]()
	var ai = 0

	while ai < argc {
		arg_id := f.extra[ex + 1 + ai]
		is_var := (
			ai < callee.param_is_var.length().to_int_wrapping()
			and callee.param_is_var[ai]
		)
		arg_ty := f.tys[arg_id.to_int()]

		if is_var {
			arg_strs.append(f"ptr %v{arg_id}")
		} else if arg_id == MIR_NONE or arg_ty == MIR_TY_VOID {
			arg_strs.append("i8 0")
		} else {
			arg_strs.append(f"{llvm_ty_ctx(ctx, module, arg_ty)} %v{arg_id}")
		}

		ai += 1
	}

	joined := arg_strs.join(", ")

	// The call of a stack check to the body it guards reuses the check's frame.
	// Only a value the registers carry can be handed back: a larger one returns
	// through memory the check's own caller owns.
	reuse := (
		f.tail_callee == a.to_int()
		and (is_extern_direct(ty) or ty == MIR_TY_FLOAT32 or ty == MIR_TY_FLOAT64)
	)
	kind := if reuse { "musttail call" } else { "call" }
	callee_sym := ctx_fn_sym(ctx, module, a.to_int())

	if ty == MIR_TY_VOID {
		lines.append(f"  {kind} void {callee_sym}({joined})")
	} else {
		lines.append(
			f"  %v{id} = {kind} {llvm_ty_ctx(ctx, module, ty)} {callee_sym}({joined})"
		)
	}
}

// The LLVM type of a list item: a `void` item takes the byte a `void` takes inside a
// `Result` or an optional.
fn llvm_item_ty(ctx &EmitCtx, module &MirModule, ty UInt32) String {
	if ty == MIR_TY_VOID { return "i8" }
	return llvm_ty_ctx(ctx, module, ty)
}

// The operand text of a list item: a `void` value has no register (or none at all),
// its byte is 0.
fn item_operand(f &MirFunc, v UInt32, ety &String) String {
	if ety == "i8" and (v == MIR_NONE or f.tys[v.to_int()] == MIR_TY_VOID) {
		return "0"
	}
	return f"%v{v}"
}

fn emit_inst(
	ctx &EmitCtx, module &MirModule, f &MirFunc, f_idx Int, id UInt32,
	var lines &List[String], next_is_unwind Bool = false, exit_block Int = -1
) Void {
	i := id.to_int()
	op := f.ops[i]
	ty := f.tys[i]
	a := f.a[i]
	b := f.b[i]

	if op == MOP_STR_SCALAR_AT {
		emit_scalar_at(ctx, module, f, id, a, b, lines)
		return
	}

	if emit_str_op(f, op, id, a, b, lines) { return }
	if emit_list_op(ctx, module, f, op, ty, id, a, b, lines, next_is_unwind, exit_block) {
		return
	}
	if emit_map_op(ctx, module, f, op, ty, id, a, b, lines) { return }

	if op == MOP_FIELD_ADDR and is_boxed_opt(module, f.tys[a.to_int()]) {
		// The payload of a boxed optional lies in its block: the slot holds the
		// address.
		lines.append(f"  %v{id} = load ptr, ptr %v{a}")
		return
	}

	if op == MOP_FIELD_ADDR {
		sty := llvm_ty_ctx(ctx, module, f.tys[a.to_int()])
		lines.append(
			f"  %v{id} = getelementptr inbounds {sty}, ptr %v{a}, i32 0, i32 {b}"
		)
		return
	}

	if op == MOP_PTR_STORE {
		vty := llvm_ty_ctx(ctx, module, f.tys[b.to_int()])
		lines.append(f"  store {vty} %v{b}, ptr %v{a}")
		return
	}

	if op == MOP_PTR_LOAD {
		lines.append(f"  %v{id} = load {llvm_ty_ctx(ctx, module, ty)}, ptr %v{a}")
		return
	}

	// A C value, nullable pointer, or C struct at an address a `Ptr` holds.
	if op == MOP_C_LOAD {
		emit_c_load(ctx, module, ty, a, id, lines)
		return
	}

	if op == MOP_C_STORE {
		emit_c_store(ctx, module, f.tys[b.to_int()], a, b, id, lines)
		return
	}

	if op == MOP_C_SLOT {
		lines.append(f"  %cs{id} = alloca [{a} x i8], align 16")
		lines.append(f"  store [{a} x i8] zeroinitializer, ptr %cs{id}, align 16")
		lines.append(f"  %v{id} = ptrtoint ptr %cs{id} to i64")
		return
	}

	if op == MOP_C_DATA_PTR {
		if b != 0 {
			lines.append(f"  %cd{id} = load i64, ptr %v{a}")
		} else {
			lines.append(f"  %cdp{id} = extractvalue %MsList %v{a}, 0")
			lines.append(f"  %cd{id} = ptrtoint ptr %cdp{id} to i64")
		}

		lines.append(f"  %cdz{id} = icmp eq i64 %cd{id}, 0")
		lines.append(f"  %v{id} = select i1 %cdz{id}, i64 16, i64 %cd{id}")
		return
	}

	if op == MOP_PROMISE_WAIT {
		rty := llvm_ty_ctx(ctx, module, ty)
		lines.append(f"  %v{id} = select i1 true, {rty} %v{a}, {rty} %v{a}")
		return
	}

	if emit_iface_box_op(ctx, module, f, op, ty, id, a, b, lines) { return }
	if emit_scalar_enum_res_op(ctx, module, f, f_idx, op, ty, id, a, b, lines) {
		return
	}
	if emit_struct_local_op(ctx, module, f, f_idx, op, ty, id, a, b, lines) { return }
	if emit_closure_arith_op(ctx, module, f, op, ty, id, a, b, lines) { return }

	if op == MOP_CALL {
		emit_call_op(ctx, module, f, ty, id, a, b, lines, next_is_unwind)
		return
	}

	op_ty_id := f.tys[a.to_int()]
	uns := is_unsigned(op_ty_id)
	pred := if op == MOP_CMP_EQ {
		"eq"
	} else if op == MOP_CMP_NE {
		"ne"
	} else if op == MOP_CMP_LT {
		if uns { "ult" } else { "slt" }
	} else if op == MOP_CMP_LE {
		if uns { "ule" } else { "sle" }
	} else if op == MOP_CMP_GT {
		if uns { "ugt" } else { "sgt" }
	} else {
		if uns { "uge" } else { "sge" }
	}
	op_ty := llvm_ty_ctx(ctx, module, op_ty_id)

	if op_ty_id >= MIR_TY_ENUM_BASE and op_ty_id < MIR_TY_LIST_BASE {
		lines.append(f"  %et0_{id} = extractvalue {op_ty} %v{a}, 0")
		lines.append(f"  %et1_{id} = extractvalue {op_ty} %v{b}, 0")
		lines.append(f"  %v{id} = icmp {pred} i64 %et0_{id}, %et1_{id}")
		return
	}

	// Every `void` is the same value: equal, never less or greater.
	if op_ty_id == MIR_TY_VOID {
		holds := op != MOP_CMP_NE and op != MOP_CMP_LT and op != MOP_CMP_GT
		lines.append(f"  %v{id} = icmp {if holds { "eq" } else { "ne" }} i8 0, 0")
		return
	}

	if op_ty_id == MIR_TY_FLOAT32 or op_ty_id == MIR_TY_FLOAT64 {
		fpred := if op == MOP_CMP_EQ {
			"oeq"
		} else if op == MOP_CMP_NE {
			"une"
		} else if op == MOP_CMP_LT {
			"olt"
		} else if op == MOP_CMP_LE {
			"ole"
		} else if op == MOP_CMP_GT {
			"ogt"
		} else {
			"oge"
		}
		lines.append(f"  %v{id} = fcmp {fpred} {op_ty} %v{a}, %v{b}")
		return
	}

	if op_ty_id == MIR_TY_STRING {
		lines.append(f"  %sa{id} = alloca %MsString")
		lines.append(f"  %sb{id} = alloca %MsString")
		lines.append(f"  store %MsString %v{a}, ptr %sa{id}")
		lines.append(f"  store %MsString %v{b}, ptr %sb{id}")
		lines.append(
			f"  %sc{id} = call i64 @msrt_string_compare(ptr %sa{id}, ptr %sb{id})"
		)
		lines.append(f"  %v{id} = icmp {pred} i64 %sc{id}, 0")
		return
	}

	lines.append(f"  %v{id} = icmp {pred} {op_ty} %v{a}, %v{b}")
}

fn build_fn_name_to_idx(module &MirModule) Map[String, Int] {
	var out = Map[String, Int]()

	for fi in 0..module.funcs.length().to_int_wrapping() {
		f := module.funcs[fi]
		if f.is_extern or f.blocks.is_empty() { continue }

		if not out.contains(f.name) { out[f.name.clone()] = fi }
	}

	return out
}

fn find_concrete_method(module &MirModule, name &String) Int {
	for fi in 0..module.funcs.length().to_int_wrapping() {
		f := module.funcs[fi]
		if not f.is_extern and not f.blocks.is_empty() and f.name == name {
			return fi
		}
	}

	return -1
}

fn ctx_find_concrete_method(ctx &EmitCtx, module &MirModule, name &String) Int {
	if ctx.has_fn_index {
		return ctx.plan.fn_name_to_idx.get(name) or -1
	}
	return find_concrete_method(module, name)
}

// Every `alloca` of a function body moves to its entry block, where LLVM can promote
// it to a register and where a loop does not grow the stack with each pass.
// The label the next instruction of the function goes under: a block can be several
// LLVM blocks, and an edge leaves from the last of them.
fn current_label(lines &List[String], b_idx Int) String {
	var k = lines.length().to_int_wrapping() - 1

	while k >= 0 {
		ln := lines[k]
		is_label := ln.ends_with(":")
		indented := ln.starts_with(" ")
		if is_label and not indented {
			return ln.slice(0, ln.length() - 1)
		}

		k -= 1
	}

	return f"bb{b_idx}"
}

// Records what the edges of terminator `term` pass, each as `[ %v, %label ]` for the
// target's phi.
fn note_edges(
	f &MirFunc, term UInt32, label &String, var incoming &List[List[List[String]]]
) Void {
	targets := term_targets(f, term)
	for e in 0..targets.length().to_int_wrapping() {
		note_edge(f, term, e, label, incoming)
	}
}

// Records what edge `e` of `term` passes when it is taken from the LLVM block `label`.
fn note_edge(
	f &MirFunc, term UInt32, e Int, label &String,
	var incoming &List[List[List[String]]]
) Void {
	t := term_targets(f, term)[e].to_int()
	args := edge_args_of(f, term, e)

	for k in 0..args.length().to_int_wrapping() {
		while incoming[t].length().to_int_wrapping() <= k {
			incoming[t].append(List[String]())
		}
		incoming[t][k].append(f"[ %v{args[k]}, %{label} ]")
	}
}

// The `phi` of every block parameter, at the head of its block. A parameter nothing
// reaches is poison.
fn emit_phis(
	ctx &EmitCtx, module &MirModule, f &MirFunc, phi_at &List[Int],
	incoming &List[List[List[String]]], var lines &List[String]
) Void {
	var b_idx = f.blocks.length().to_int_wrapping() - 1

	while b_idx >= 0 {
		n := block_param_count(f, b_idx.to_uint32() or 0)

		for k_rev in 0..n {
			k := n - 1 - k_rev
			id := f.blocks[b_idx].insts[k]
			ty := llvm_ty_ctx(ctx, module, f.tys[id.to_int()])
			edges := if k < incoming[b_idx].length().to_int_wrapping() {
				incoming[b_idx][k].clone()
			} else {
				[]
			}
			text := if edges.is_empty() {
				f"  %v{id} = freeze {ty} poison"
			} else {
				f"  %v{id} = phi {ty} {edges.join(", ")}"
			}
			lines.insert(phi_at[b_idx].to_uint64_wrapping(), text)
		}

		b_idx -= 1
	}
}

fn hoist_allocas(var lines &List[String], at, from Int) Void {
	n := lines.length()
	var alloca_idx = List[Int]()

	for k in from..n.to_int_wrapping() {
		ln := lines[k]
		if ln.starts_with("  %") and ln.contains(" = alloca ") {
			alloca_idx.append(k)
		}
	}

	h := alloca_idx.length()
	if h == 0 { return }

	hoisted := alloca_idx.map(k => lines[k].clone())
	middle := (at..from).map(k => lines[k].clone())

	// Move non-alloca body lines right into `[from + h .. n)`, leaving lines past the
	// last alloca untouched in place.
	var write = n.to_int_wrapping() - 1
	var ai = h.to_int_wrapping() - 1
	var k = n.to_int_wrapping() - 1

	while k >= from {
		if ai >= 0 and k == alloca_idx[ai] {
			ai -= 1
		} else {
			if write != k { lines[write.to_uint64_wrapping()] = lines[k].clone() }
			write -= 1
		}

		k -= 1
	}

	for mi in 0..middle.length().to_int_wrapping() {
		lines[(at + h.to_int_wrapping() + mi).to_uint64_wrapping()] = middle[mi].clone()
	}
	for hi in 0..h {
		lines[(at + hi.to_int_wrapping()).to_uint64_wrapping()] = hoisted[hi].clone()
	}
}

fn has_mir_func(module &MirModule, name &String) Bool {
	for f in module.funcs {
		if f.name == name and not f.is_extern and not f.blocks.is_empty() {
			return true
		}
	}
	return false
}

fn has_boxed_vtable(module &MirModule, cty, isid UInt32) Bool {
	for f in module.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		for i in 0..f.ops.length().to_int_wrapping() {
			if (
				f.ops[i] == MOP_IFACE_BOX and f.tys[f.a[i].to_int()] == cty
				and f.b[i] == isid
			) {
				return true
			}
		}
	}

	return false
}

fn ctx_has_mir_func(ctx &EmitCtx, module &MirModule, name &String) Bool {
	if ctx.has_fn_index {
		return ctx.plan.fn_name_to_idx.contains(name)
	}
	return has_mir_func(module, name)
}

fn emit_iface_vtables(ctx &EmitCtx, module &MirModule, var lines &List[String]) Void {
	var seen = Map[String, Bool]()

	for f in module.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		for i in 0..f.ops.length().to_int_wrapping() {
			if f.ops[i] != MOP_IFACE_BOX { continue }

			cty := f.tys[f.a[i].to_int()]
			isid := f.b[i]
			key := ctx_vtable_sym(ctx, module, cty, isid)
			if seen.contains(key) { continue }

			seen[key.clone()] = true

			iface := module.structs[isid.to_int()]
			var vt_entries = List[String]()

			for mi in 0..iface.iface_methods.length().to_int_wrapping() {
				built := module.vtable_thunks.get(f"{cty}.{isid}.{mi}")

				if built != null {
					vt_entries.append(f"ptr {ctx_fn_sym(ctx, module, built.to_int())}")
					continue
				}

				mf := module.funcs[iface.iface_methods[mi].to_int()]
				rty_s := llvm_ty_ctx(ctx, module, mf.ret_type)
				vt_stem := if ctx.multi {
					key.slice(1, key.length())
				} else {
					f"{cty}.{isid}"
				}
				tsym := f"@.thunk.{vt_stem}.{mi}"
				vt_entries.append(f"ptr {tsym}")

				var pdecls = ["ptr %self"]
				for pi in 1..mf.param_count.to_int() {
					pdecls.append(
						f"{llvm_ty_ctx(ctx, module, mf.local_types[pi])} %p{pi}"
					)
				}
				lines.append(f"define internal {rty_s} {tsym}({pdecls.join(", ")}) \{")

				sep := (mf.name.last_index_of("__") or 18446744073709551615).to_int_wrapping()
				mname := if sep >= 0 {
					mf.name.slice((sep + 2).to_uint64_wrapping(), mf.name.length())
				} else {
					mf.name.clone()
				}

				if mir_is_bytes(cty) and mname == "as_bytes" {
					lines.append("  %out = alloca %MsList")
					lines.append("  call void @msrt_bytes_copy(ptr %self, ptr %out)")
					lines.append("  %v = load %MsList, ptr %out")
					lines.append("  ret %MsList %v")
				} else if cty == MIR_TY_STRING and mname == "as_bytes" {
					lines.append("  %out = alloca %MsList")
					lines.append(
						"  call void @msrt_string_to_bytes(ptr %self, ptr %out)"
					)
					lines.append("  %v = load %MsList, ptr %out")
					lines.append("  ret %MsList %v")
				} else if (
					mname == "compare"
					and mf.param_count == 2
					and mf.ret_type == MIR_TY_INT
					and mf.local_types[
						1
					] == MIR_TY_STRUCT_BASE + isid
					and (
						cty == MIR_TY_INT or cty == MIR_TY_INT8 or cty == MIR_TY_INT16
						or cty == MIR_TY_INT32 or cty == MIR_TY_UINT8
						or cty == MIR_TY_UINT16 or cty == MIR_TY_UINT32
						or cty == MIR_TY_UINT64 or cty == MIR_TY_BOOL
						or cty == MIR_TY_FLOAT32 or cty == MIR_TY_FLOAT64
						or cty == MIR_TY_STRING
					)
				) {
					lines.append("  %op = extractvalue { ptr, ptr } %p1, 0")

					if cty == MIR_TY_STRING {
						lines.append(
							"  %r = call i64 @msrt_string_compare(ptr %self, ptr %op)"
						)
						lines.append("  ret i64 %r")
					} else if cty == MIR_TY_FLOAT32 or cty == MIR_TY_FLOAT64 {
						ft := if cty == MIR_TY_FLOAT32 { "float" } else { "double" }
						lines.append(f"  %a = load {ft}, ptr %self")
						lines.append(f"  %b = load {ft}, ptr %op")
						lines.append(f"  %lt = fcmp olt {ft} %a, %b")
						lines.append(f"  %gt = fcmp ogt {ft} %a, %b")
						lines.append("  %g1 = select i1 %gt, i64 1, i64 0")
						lines.append("  %r = select i1 %lt, i64 -1, i64 %g1")
						lines.append("  ret i64 %r")
					} else {
						lt_op := if (
							cty == MIR_TY_INT or cty == MIR_TY_INT8
							or cty == MIR_TY_INT16 or cty == MIR_TY_INT32
						) {
							"slt"
						} else {
							"ult"
						}
						gt_op := if (
							cty == MIR_TY_INT or cty == MIR_TY_INT8
							or cty == MIR_TY_INT16 or cty == MIR_TY_INT32
						) {
							"sgt"
						} else {
							"ugt"
						}
						it := llvm_ty_ctx(ctx, module, cty)
						lines.append(f"  %a = load {it}, ptr %self")
						lines.append(f"  %b = load {it}, ptr %op")
						lines.append(f"  %lt = icmp {lt_op} {it} %a, %b")
						lines.append(f"  %gt = icmp {gt_op} {it} %a, %b")
						lines.append("  %g1 = select i1 %gt, i64 1, i64 0")
						lines.append("  %r = select i1 %lt, i64 -1, i64 %g1")
						lines.append("  ret i64 %r")
					}
				} else {
					var cfi = ctx_find_concrete_method(
						ctx, module, f"__iface_bi_{cty}_{isid}_{mi}"
					)

					if cfi < 0 and cty >= MIR_TY_STRUCT_BASE and cty < MIR_TY_LIST_BASE {
						// A struct or an enum that implements the interface.
						cs_name := if cty >= MIR_TY_ENUM_BASE {
							module.enums[(cty - MIR_TY_ENUM_BASE).to_int()].name
						} else {
							module.structs[(cty - MIR_TY_STRUCT_BASE).to_int()].name
						}
						cfi = ctx_find_concrete_method(
							ctx, module, f"{cs_name}__{mname}"
						)
					}

					if cfi >= 0 {
						cf := module.funcs[cfi]
						var cargs = List[String]()
						c_is_var := (
							not cf.param_is_var.is_empty() and cf.param_is_var[0]
						)

						if c_is_var {
							cargs.append("ptr %self")
						} else {
							cs_ty := llvm_ty_ctx(ctx, module, cty)
							lines.append(f"  %sv = load {cs_ty}, ptr %self")
							cargs.append(f"{cs_ty} %sv")
						}

						for pi in 1..cf.param_count.to_int() {
							cpt := llvm_ty_ctx(ctx, module, cf.local_types[pi])
							p_is_var := (
								pi < cf.param_is_var.length().to_int_wrapping()
								and cf.param_is_var[pi]
							)

							if (
								pi < mf.param_count.to_int()
								and llvm_ty_ctx(ctx, module, mf.local_types[pi]) == cpt
							) {
								cargs.append(f"{cpt} %p{pi}")
							} else if (
								pi < mf.param_count.to_int()
								and mf.local_types[pi] == MIR_TY_STRUCT_BASE + isid
								and cf.local_types[pi] == cty
							) {
								if mname == "equals" and mf.ret_type == MIR_TY_BOOL {
									lines.append(
										f"  %ovt{pi} = extractvalue \{ ptr, ptr \} %p{pi}, 1"
									)
									lines.append(
										f"  %ovi{pi} = ptrtoint ptr %ovt{pi} to i64"
									)
									lines.append(f"  %ovm{pi} = and i64 %ovi{pi}, -2")
									lines.append(
										f"  %ovp{pi} = inttoptr i64 %ovm{pi} to ptr"
									)
									lines.append(
										f"  %oveq{pi} = icmp eq ptr %ovp{pi}, {ctx_vtable_sym(ctx, module, cty, isid)}"
									)
									lines.append(
										f"  br i1 %oveq{pi}, label %eq_ok_{pi}, label %eq_ne_{pi}"
									)
									lines.append(f"eq_ne_{pi}:")
									lines.append("  ret i1 false")
									lines.append(f"eq_ok_{pi}:")
								}

								lines.append(
									f"  %od{pi} = extractvalue \{ ptr, ptr \} %p{pi}, 0"
								)

								if p_is_var {
									cargs.append(f"ptr %od{pi}")
								} else {
									lines.append(f"  %ov{pi} = load {cpt}, ptr %od{pi}")
									cargs.append(f"{cpt} %ov{pi}")
								}
							} else {
								cargs.append(f"{cpt} zeroinitializer")
							}
						}

						crty := llvm_ty_ctx(ctx, module, cf.ret_type)
						frees_box := not c_is_var and cf.recv_move

						if cf.ret_type == MIR_TY_VOID {
							lines.append(
								f"  call void {ctx_fn_sym(ctx, module, cfi)}({cargs.join(", ")})"
							)
							if frees_box {
								lines.append(
									f"  call void @{free_fn(module)}(ptr %self)"
								)
							}

							if mf.ret_type == MIR_TY_VOID {
								lines.append("  ret void")
							} else {
								lines.append(f"  ret {rty_s} zeroinitializer")
							}
						} else {
							lines.append(
								f"  %r = call {crty} {ctx_fn_sym(ctx, module, cfi)}({cargs.join(", ")})"
							)
							if frees_box {
								lines.append(
									f"  call void @{free_fn(module)}(ptr %self)"
								)
							}

							if mf.ret_type == MIR_TY_VOID {
								lines.append("  ret void")
							} else if crty == rty_s {
								lines.append(f"  ret {rty_s} %r")
							} else {
								lines.append(f"  ret {rty_s} zeroinitializer")
							}
						}
					} else if mf.ret_type == MIR_TY_VOID {
						lines.append("  ret void")
					} else {
						lines.append(f"  ret {rty_s} zeroinitializer")
					}
				}

				lines.append("}")
			}

			drop_fn := f"__idrop_{cty}"
			copy_fn := f"__icopy_{cty}"
			bcopy_fn := f"__ibcopy_{cty}"
			vt_entries.append(
				if ctx_has_mir_func(ctx, module, drop_fn) {
					f"ptr {ctx_fn_sym_by_name(ctx, drop_fn)}"
				} else {
					"ptr null"
				}
			)
			vt_entries.append(
				if ctx_has_mir_func(ctx, module, copy_fn) {
					f"ptr {ctx_fn_sym_by_name(ctx, copy_fn)}"
				} else {
					"ptr null"
				}
			)
			vt_entries.append(
				if ctx_has_mir_func(ctx, module, bcopy_fn) {
					f"ptr {ctx_fn_sym_by_name(ctx, bcopy_fn)}"
				} else {
					"ptr null"
				}
			)

			text_fn := f"__itext_{cty}"
			vt_entries.append(
				if ctx_has_mir_func(ctx, module, text_fn) {
					f"ptr {ctx_fn_sym_by_name(ctx, text_fn)}"
				} else {
					"ptr null"
				}
			)

			vt_sym := ctx_vtable_sym(ctx, module, cty, isid)
			vt_link := if ctx.multi { "" } else { "private " }
			lines.append(
				f"{vt_sym} = {vt_link}unnamed_addr constant [{vt_entries.length()} x ptr] [{vt_entries.join(", ")}]"
			)
		}
	}
}

type DebugMeta {
	enabled Bool
	next_id UInt32
	nodes List[String]
	loc_cache Map[String, UInt32]
	str_offsets Map[String, UInt32]
	str_bytes List[String]
	str_len Int
	func_entries List[String]
	line_entries List[String]
	// One per line entry: 0 for the function itself, else the module-wide scope number.
	line_scopes List[Int]
	// The inlined callees of every function (`MsScopeEntry`), numbered from 1.
	scope_entries List[String]
	site_seq Int
	use_file_map Bool = false
	file_map Map[Int, Int] = Map[Int, Int]()
	file_str_offs Map[Int, UInt32] = Map[Int, UInt32]()
}

fn span_line(module &MirModule, file_id, offset UInt32) Int {
	fi := file_id.to_int()
	if fi < 0 or fi >= module.source_line_starts.length().to_int_wrapping() { return 1 }

	starts := module.source_line_starts[fi]
	if starts.is_empty() { return 1 }

	var lo = 0
	var hi = starts.length().to_int_wrapping() - 1

	while lo < hi {
		mid := (lo + hi + 1) / 2

		if starts[mid] <= offset {
			lo = mid
		} else {
			hi = (mid - 1)
		}
	}

	return lo + 1
}

fn dbg_quote(text &String) String => text.replace("\\", "\\\\").replace("\"", "\\\"")

fn var DebugMeta.intern_str(text &String) UInt32 {
	found := self.str_offsets.get(text)
	if found != null { return found }

	off := self.str_len.to_uint32() or 0
	self.str_offsets[text.clone()] = off
	self.str_bytes.append(llvm_escape_bytes(text))
	self.str_bytes.append("\\00")
	self.str_len += (text.length() + 1).to_int_wrapping()
	return off
}

fn var DebugMeta.intern_source_file(module &MirModule, fi Int) UInt32 {
	cached := self.file_str_offs.get(fi)
	if cached != null { return cached }

	off := self.intern_str(display_source_file(module.source_files[fi]))
	self.file_str_offs[fi] = off
	return off
}

// An instruction line that calls: a plain, value-returning or `notail` call.
fn is_call_line(ln &String) Bool {
	return (
		ln.starts_with("  call ") or ln.starts_with("  notail call ")
		or ln.starts_with("  musttail call ") or ln.contains(" = call ")
		or ln.contains(" = musttail call ")
	)
}

fn is_non_intrinsic_call(ln &String) Bool {
	if not is_call_line(ln) { return false }
	if ln.contains("@llvm.") { return false }
	if (
		ln.contains("@msrt_string_free(") or ln.contains("@msrt_bytes_free(")
		or ln.contains("@msrt_unwinding_pause(")
		or ln.contains("@msrt_unwinding_resume(") or ln.contains("@msrt_string_clone(")
		or ln.contains("@msrt_string_concat(") or ln.contains("@msrt_string_eq(")
		or ln.contains("@msrt_int_to_string(") or ln.contains("@ms_list_extend_grow(")
		or ln.contains("@msrt_bytes_clone(")
	) {
		return false
	}

	return true
}

fn is_synthetic_span(
	file, start, end UInt32
) Bool => (file == 0 and start == 0 and end == 0)

fn var DebugMeta.alloc_sp(
	module &MirModule, name, fn_sym, shown &String, file_id, offset UInt32, has_scopes,
	is_stub Bool
) UInt32 {
	if not self.enabled { return 0 }

	is_hidden := is_trace_hidden_adapter(name) or is_stub

	// Compiler-generated adapters (`__fnref_*`, `__bm_*`) and stack-check stubs
	// (`tail_callee >= 0`) are no frame of their own in a trace: the function they
	// forward to is the one that ran. Stack-check stubs can repeat thousands of
	// times on the call stack, so they must match `ms_frames_find_function` with
	// line 0 (`spend_step`) rather than counting against `MS_FRAMES_NATIVE_MAX`.
	if is_hidden and not has_scopes {
		stub_size := if is_stub { 1048576 } else { 0 }
		(
			self
			.func_entries
			.append(
				f"  %MsFuncEntry \{ ptr {fn_sym}, i32 {stub_size}, i32 0, i32 0, i32 0 \}"
			)
		)
		return 0
	}

	sp_id := self.next_id
	self.next_id += 1

	fi := file_id.to_int()
	var fmd = 1

	if self.use_file_map {
		mapped := self.file_map.get(fi)
		if mapped != null { fmd = 5 + mapped }
	} else if fi >= 0 and fi < module.source_files.length().to_int_wrapping() {
		fmd = 5 + fi
	}

	line := if is_hidden { 0 } else { span_line(module, file_id, offset) }
	dname := if is_hidden { "" } else { display_fn_name(shown) }
	fname := if fi >= 0 and fi < module.source_files.length().to_int_wrapping() {
		display_source_file(module.source_files[fi])
	} else {
		""
	}
	name_off := self.intern_str(dname)
	file_off := self.intern_str(fname)
	(self.func_entries.append(
		f"  %MsFuncEntry \{ ptr {fn_sym}, i32 1048576, i32 {name_off}, i32 {file_off}, i32 {line} \}"
	))
	(self.nodes.append(
		f"!{sp_id} = distinct !DISubprogram(name: \"{dbg_quote(dname)}\", scope: !{fmd}, file: !{fmd}, line: {line}, type: !4, scopeLine: {line}, spFlags: DISPFlagDefinition, unit: !0)"
	))
	return sp_id
}

fn var DebugMeta.loc_suffix(sp_id UInt32, line Int) String {
	if not self.enabled or sp_id == 0 { return "" }

	key := f"{sp_id}:{line}"
	found := self.loc_cache.get(key)
	if found != null { return f", !dbg !{found}" }

	loc_id := self.next_id
	self.next_id += 1
	self.loc_cache[key] = loc_id
	(self.nodes.append(
		f"!{loc_id} = !DILocation(line: {line}, column: 1, scope: !{sp_id})"
	))
	return f", !dbg !{loc_id}"
}

// Registers the inlined bodies of `f`, skipping compiler-generated adapter scopes
// (`__fnref_*`, `__bm_*`) so they never appear in fault traces. Returns a map from
// 1-based local scope id (0 = `f` itself) to module-wide 1-based scope id.
fn var DebugMeta.add_scopes(module &MirModule, f &MirFunc) List[Int] {
	var scope_map = [0]
	in_adapter := is_trace_hidden_adapter(f.name)

	for s in 0..f.scopes.length().to_int_wrapping() {
		sc := f.scopes[s]

		if is_trace_hidden_adapter(sc.name) {
			p := sc.parent.to_int()
			mapped := if p >= 0 and p < scope_map.length().to_int_wrapping() {
				scope_map[p]
			} else {
				0
			}
			scope_map.append(mapped)
			continue
		}

		// Walk past any enclosing adapter scopes so the inlined callee points
		// directly to the real caller and its call site.
		var parent = sc.parent.to_int()
		var call_sp = sc.call.clone()
		var steps = 0

		while (
			parent > 0 and parent <= f.scopes.length().to_int_wrapping()
			and steps < f.scopes.length().to_int_wrapping()
			and is_trace_hidden_adapter(f.scopes[parent - 1].name)
		) {
			call_sp = f.scopes[parent - 1].call.clone()
			parent = f.scopes[parent - 1].parent.to_int()
			steps += 1
		}

		name_off := self.intern_str(display_fn_name(sc.name))
		fi := sc.file.to_int()
		file_off := if fi >= 0 and fi < module.source_files.length().to_int_wrapping() {
			self.intern_str(display_source_file(module.source_files[fi]))
		} else {
			4294967295
		}
		mapped_parent := if parent >= 0 and parent < scope_map.length().to_int_wrapping() {
			scope_map[parent]
		} else {
			0
		}
		call_line := if (
			(mapped_parent == 0 and in_adapter)
			or is_synthetic_span(call_sp.file, call_sp.start, call_sp.end)
		) {
			0
		} else {
			span_line(module, call_sp.file, call_sp.start)
		}
		(
			self
			.scope_entries
			.append(
				f"  %MsScopeEntry \{ i32 {name_off}, i32 {file_off}, i32 {mapped_parent}, i32 {call_line} \}"
			)
		)
		scope_map.append(self.scope_entries.length().to_int_wrapping())
	}

	return scope_map
}

// One line entry, with the scope of the instruction it names.
fn var DebugMeta.add_line(entry String, scope Int) Void {
	self.line_entries.append(entry)
	self.line_scopes.append(scope)
}

fn emit_func_with_dbg(
	ctx &EmitCtx, module &MirModule, f &MirFunc, f_idx, str_idx Int, var dbg &DebugMeta,
	var lines &List[String]
) Void {
	params := (0..f.param_count.to_int()).map(
		p => if p < f.param_is_var.length().to_int_wrapping() and f.param_is_var[
			p
		] {
			f"ptr %l{p}"
		} else {
			f"{field_ty(ctx, module, f.local_types[p])} %p{p}"
		}
	)
	fn_sym := ctx_fn_sym(ctx, module, f_idx)
	sp_id := dbg.alloc_sp(
		module, f.name, fn_sym,
		if f.display.is_empty() { f.name.clone() } else { f.display.clone() },
		f.span.file, f.span.start, not f.scopes.is_empty(), f.tail_callee >= 0
	)
	scope_map := if sp_id != 0 {
		dbg.add_scopes(module, f)
	} else {
		[0]
	}
	sp_sfx := if sp_id != 0 { f" !dbg !{sp_id}" } else { "" }
	fp_attr := if dbg.enabled {
		" nounwind noinline uwtable \"frame-pointer\"=\"non-leaf\" \"disable-tail-calls\"=\"true\""
	} else {
		""
	}

	// A field default is only reached through a shape table, so LLVM drops it when none
	// names it.
	linkage := if not ctx.multi and f.name.starts_with(
		"__default_"
	) { "internal " } else { "" }
	lines.append(
		f"define {linkage}{llvm_ty_ctx(ctx, module, f.ret_type)} {fn_sym}({params.join(", ")}){fp_attr}{sp_sfx} \{"
	)
	lines.append("entry:")

	for l in 0..f.local_types.length().to_int_wrapping() {
		if l < f.param_is_var.length().to_int_wrapping() and f.param_is_var[l] {
			continue
		}

		if l < f.local_is_ptr.length().to_int_wrapping() and f.local_is_ptr[l] {
			lines.append(f"  %l{l} = alloca ptr")
		} else {
			lines.append(f"  %l{l} = alloca {field_ty(ctx, module, f.local_types[l])}")
		}
	}

	entry_end := lines.length()

	for p in 0..f.param_count.to_int() {
		if p < f.param_is_var.length().to_int_wrapping() and f.param_is_var[p] {
			continue
		}

		lines.append(
			f"  store {field_ty(ctx, module, f.local_types[p])} %p{p}, ptr %l{p}"
		)
	}

	if (
		f.ops.contains(MOP_UNWINDING) or f.ops.contains(MOP_STACK_LOW)
		or f.ops.contains(MOP_STR_SCALAR_AT)
	) {
		emit_stack_region(lines)
	}
	if f.ops.contains(MOP_UNWINDING) or f.ops.contains(MOP_STR_SCALAR_AT) {
		emit_unwinding_address(lines)
	}
	lines.append("  br label %bb0")

	entry_allocas_at := entry_end
	body_from := lines.length()
	in_adapter := is_trace_hidden_adapter(f.name)

	// Where each block's `phi` lines go, and the values each edge brings to the block's
	// parameters as `[ %v, %label ]`, by block and parameter.
	var phi_at = [0].repeated(f.blocks.length())
	var incoming = (0..f.blocks.length().to_int_wrapping()).map(
		_i => List[List[String]]()
	)

	for b_idx in 0..f.blocks.length().to_int_wrapping() {
		blk := f.blocks[b_idx]
		lines.append(f"bb{b_idx}:")
		phi_at[b_idx.to_uint64_wrapping()] = lines.length().to_int_wrapping()

		var last_loc_file UInt32 = 4294967295
		var last_loc_line = -1
		var last_loc_scope = -1

		for ii in 0..blk.insts.length().to_int_wrapping() {
			id := blk.insts[ii]
			if f.ops[id.to_int()] == MOP_BLOCK_PARAM { continue }

			next_is_unwind := (
				ii + 1 < blk.insts.length().to_int_wrapping()
				and f.ops[blk.insts[ii + 1].to_int()] == MOP_UNWINDING
			)
			before := lines.length()
			exit_block := unwind_exit_after(f, blk.insts, blk.term, ii)
			after_checked_access := (
				ii > 0
				and module.uses_runtime
				and f.ops[id.to_int()] == MOP_UNWINDING
				and (
					f.ops[blk.insts[ii - 1].to_int()] == MOP_LIST_GET
					or f.ops[blk.insts[ii - 1].to_int()] == MOP_LIST_SET
				)
			)

			if after_checked_access {
				prev_exit := unwind_exit_after(f, blk.insts, blk.term, (ii - 1))

				if prev_exit >= 0 {
					// The access branched to the exit itself when it faulted.
					lines.append(f"  %v{id} = icmp ne i8 0, 0")
				} else {
					// The access read the byte on its fault path only.
					lines.append(f"  %v{id} = icmp ne i8 %uw{blk.insts[ii - 1]}, 0")
				}
			} else {
				emit_inst(
					ctx, module, f, str_idx, id, lines, next_is_unwind, exit_block
				)

				// A faulting access branches to the exit itself: an edge the exit's
				// phis need to hear of, passing what the branch's edge would.
				if (
					module.uses_runtime
					and exit_block >= 0
					and (
						f.ops[id.to_int()] == MOP_LIST_GET
						or f.ops[id.to_int()] == MOP_LIST_SET
					)
				) {
					note_edge(f, blk.term, 0, f"trap{id}", incoming)
				}
			}

			if sp_id != 0 {
				var any_call = false

				for k in before..lines.length() {
					if is_call_line(lines[k]) {
						any_call = true
						break
					}
				}

				if any_call {
					var inner_scope = mir_scope_of(f, id).to_int()
					var sp = f.spans[id.to_int()].clone()
					var steps = 0

					while (
						inner_scope > 0
						and inner_scope <= f.scopes.length().to_int_wrapping()
						and steps < f.scopes.length().to_int_wrapping()
						and is_trace_hidden_adapter(f.scopes[inner_scope - 1].name)
					) {
						sp = f.scopes[inner_scope - 1].call.clone()
						inner_scope = f.scopes[inner_scope - 1].parent.to_int()
						steps += 1
					}

					line_scope := if inner_scope >= 0 and inner_scope < scope_map.length().to_int_wrapping() {
						scope_map[inner_scope]
					} else {
						0
					}
					synthetic := (
						is_synthetic_span(sp.file, sp.start, sp.end)
						or (line_scope == 0 and in_adapter)
					)
					line := if synthetic {
						0
					} else {
						span_line(module, sp.file, sp.start)
					}
					sfx := dbg.loc_suffix(sp_id, line)
					var has_call = false
					var trap_lbl = ""

					for k in before..lines.length() {
						if lines[k].ends_with(":") {
							ln := lines[k]
							if ln == f"trap{id}:" or ln == f"sa_slow{id}:" {
								trap_lbl = ln.slice(0, ln.length() - 1)
							}
							continue
						}

						if is_call_line(lines[k]) {
							if is_non_intrinsic_call(lines[k]) { has_call = true }
							lines[k] = f"{lines[k]}{sfx}"
						}
					}

					if has_call {
						fi := sp.file.to_int()
						file_off := if (
							not synthetic and fi >= 0
							and fi < module.source_files.length().to_int_wrapping()
						) {
							dbg.intern_source_file(module, fi)
						} else {
							4294967295
						}

						if not trap_lbl.is_empty() {
							dbg.add_line(
								f"  %MsLineEntry \{ ptr blockaddress({fn_sym}, %{trap_lbl}), i32 {line}, i32 {file_off} \}",
								line_scope,
							)
						} else if (
							file_off != last_loc_file or line != last_loc_line
							or line_scope != last_loc_scope
						) {
							last_loc_file = file_off
							last_loc_line = line
							last_loc_scope = line_scope

							site := dbg.site_seq
							dbg.site_seq += 1

							tail := (before..lines.length()).map(k => lines[k].clone())
							while lines.length() > before {
								void lines.pop()
							}
							lines.append(f"  br label %ms_loc_{site}")
							lines.append(f"ms_loc_{site}:")
							lines.append_all(tail)
							dbg.add_line(
								f"  %MsLineEntry \{ ptr blockaddress({fn_sym}, %ms_loc_{site}), i32 {line}, i32 {file_off} \}",
								line_scope,
							)
						}
					}
				}
			}
		}

		if blk.term == MIR_NONE {
			lines.append("  unreachable")
			continue
		}

		t := blk.term.to_int()
		top := f.ops[t]
		if top == MOP_JMP or top == MOP_BRIF {
			note_edges(f, blk.term, current_label(lines, b_idx), incoming)
		}

		if top == MOP_JMP {
			lines.append(f"  br label %bb{f.a[t]}")
		} else if top == MOP_BRIF {
			ex := f.b[t].to_int()
			lines.append(
				f"  br i1 %v{f.a[t]}, label %bb{f.extra[ex]}, label %bb{f.extra[ex + 1]}"
			)
		} else if top == MOP_RET {
			if f.ret_type == MIR_TY_VOID {
				lines.append("  ret void")
			} else if f.a[t] == MIR_NONE {
				lines.append(
					f"  ret {llvm_ty_ctx(ctx, module, f.ret_type)} zeroinitializer"
				)
			} else {
				rty := llvm_ty_ctx(ctx, module, f.ret_type)
				vty := llvm_ty_ctx(ctx, module, f.tys[f.a[t].to_int()])

				if vty == rty {
					lines.append(f"  ret {rty} %v{f.a[t]}")
				} else {
					lines.append(f"  ret {rty} zeroinitializer")
				}
			}
		} else {
			lines.append("  unreachable")
		}
	}

	emit_phis(ctx, module, f, phi_at, incoming, lines)
	hoist_allocas(
		lines, entry_allocas_at.to_int_wrapping(), body_from.to_int_wrapping()
	)
	lines.append("}")
	lines.append("")
}

fn emit_llvm_prelude_decls(uses_runtime Bool, var lines &List[String]) Void {
	lines.append("declare void @exit(i32) noreturn")
	lines.append("declare ptr @llvm.frameaddress.p0(i32)")
	lines.append("declare i64 @llvm.smax.i64(i64, i64)")
	lines.append("declare i64 @llvm.smin.i64(i64, i64)")
	lines.extend(SCALAR_INTRINSICS.clone())
	lines.append("declare void @msrt_task_grow(ptr, ptr) cold")
	for w in ["i8", "i16", "i32", "i64"] {
		for s in ["s", "u"] {
			for op in ["add", "sub", "mul"] {
				lines.append(
					f"declare \{ {w}, i1 \} @llvm.{s}{op}.with.overflow.{w}({w}, {w})"
				)
			}
		}
	}
	lines.append("%MsString = type { ptr, i64 }")
	lines.append("%MsJoinFrame = type { %MsString, ptr }")
	lines.append("%MsList = type { ptr, i64, i64 }")
	lines.append("%MsMap = type { ptr, ptr, i64, i64, i64, i64, ptr }")
	lines.append(
		"%MsTypeDesc = type { i32, i32, i32, i32, ptr, ptr, ptr, ptr, ptr, ptr }"
	)
	if not uses_runtime { return }

	lines.append("declare ptr @msrt_alloc(i64)")
	lines.append("declare void @msrt_free(ptr)")
	lines.append("declare i32 @msrt_start(ptr, ptr, i32, ptr)")
	lines.append("declare void @msrt_post_int_overflow() noduplicate")
	lines.append("declare void @msrt_post_int_range() noduplicate")
	lines.append("declare void @msrt_post_index(i64, i64) noduplicate")
	lines.append("declare void @msrt_post_list_index(i64, i64, i64) noduplicate")
	lines.append("declare void @msrt_post_div_zero() noduplicate")
	lines.append("declare void @msrt_post_div_overflow(i64, i64) noduplicate")
	lines.append("declare void @msrt_post_rem_zero() noduplicate")
	lines.append("declare void @msrt_io_write_stdout_end(ptr, ptr)")
	lines.append("declare void @msrt_io_write_stderr(ptr)")
	lines.append("declare void @msrt_int_to_string(i64, ptr)")
	lines.append("declare void @msrt_uint_to_string(i64, ptr)")
	lines.append("declare void @msrt_float_to_string(double, ptr)")
	lines.append("declare void @msrt_float32_to_string(double, ptr)")
	lines.append("declare void @msrt_string_concat(ptr, ptr, ptr)")
	lines.append("declare void @msrt_string_append(ptr, ptr, ptr)")
	lines.append("declare ptr @msrt_string_extend(ptr, i64)")
	lines.append("declare void @msrt_string_close(ptr)")
	lines.append("declare i8 @msrt_string_eq(ptr, ptr)")
	lines.append("declare i64 @msrt_string_hash(ptr)")
	lines.append("declare i64 @msrt_int_format(i64, ptr)")
	lines.append("declare ptr @msrt_string_open(i64, ptr)")
	lines.append("declare ptr @msrt_string_write(ptr, ptr)")
	lines.append("declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)")
	lines.append("declare i64 @msrt_string_length(ptr)")
	lines.append("declare void @msrt_string_scalar_text(ptr, i64, ptr)")
	lines.append("declare i8 @msrt_string_is_empty(ptr)")
	lines.append("declare void @msrt_string_clone(ptr, ptr)")
	lines.append("declare i8 @msrt_string_contains(ptr, ptr)")
	lines.append("declare i8 @msrt_string_starts_with(ptr, ptr)")
	lines.append("declare i8 @msrt_string_ends_with(ptr, ptr)")
	lines.append("declare void @msrt_string_slice(ptr, i64, i64, ptr)")
	lines.append("declare void @msrt_string_view(ptr, i64, i64, ptr)")
	lines.append("declare void @msrt_string_view_bytes(ptr, ptr)")
	lines.append("declare void @msrt_string_to_bytes(ptr, ptr)")
	lines.append("declare void @msrt_string_split(ptr, ptr, ptr)")
	lines.append("declare void @msrt_string_split_view_into(ptr, ptr, ptr, ptr)")
	lines.append("declare void @msrt_string_split_at(ptr, ptr, i64, ptr)")
	lines.append("declare void @msrt_string_line_at(ptr, i64, ptr, ptr)")
	lines.append("declare void @msrt_string_replace(ptr, ptr, ptr, ptr)")
	lines.append("declare void @msrt_string_trim(ptr, ptr)")
	lines.append("declare i8 @msrt_string_parse_int(ptr, ptr)")
	lines.append("declare void @msrt_string_lines(ptr, ptr)")
	lines.append("declare i64 @msrt_string_scalar_at(ptr, i64, i8, i64)")
	lines.append("declare i8 @msrt_string_last_index_of(ptr, ptr, ptr)")
	lines.append("declare void @msrt_string_repeat(ptr, i64, ptr)")
	lines.append("declare i64 @msrt_string_compare(ptr, ptr)")
	lines.append("declare i64 @msrt_string_scalar_length(ptr)")
	lines.append("declare i8 @msrt_string_index_of(ptr, ptr, ptr)")
	lines.append("declare void @msrt_string_lower(ptr, ptr)")
	lines.append("declare void @msrt_bytes_copy(ptr, ptr)")
	lines.append("declare i8 @msrt_bytes_decode_utf8(ptr, ptr)")
	lines.append("declare i8 @msrt_bytes_index_of_byte(ptr, i64, i64, ptr)")
	lines.append("declare void @msrt_bytes_view(ptr, i64, i64, ptr)")
	lines.append("declare ptr @ms_list_extend_grow(ptr, i64, i64)")
	lines.append("declare void @ms_list_reserve(ptr, i64, i64)")
	lines.append("declare i8 @msrt_list_join_fast(ptr, ptr, ptr, ptr)")
	lines.append("declare void @msrt_list_clone(ptr, ptr, ptr)")
	lines.append("declare void @msrt_list_extend(ptr, ptr, ptr)")
	lines.append("declare void @msrt_list_remove(ptr, ptr, i64)")
	lines.append("declare void @msrt_list_remove_take(ptr, ptr, i64, ptr)")
	lines.append("declare void @msrt_list_splice(ptr, ptr, i64, i64, ptr)")
	lines.append("declare void @msrt_list_splice_take(ptr, ptr, i64, i64, ptr, ptr)")
	lines.append("declare void @msrt_list_insert(ptr, ptr, i64, ptr)")
	lines.append("declare void @msrt_list_repeat(ptr, ptr, i64, ptr)")
	lines.append("declare void @msrt_list_sort_ints(ptr, i64)")
	lines.append("declare void @msrt_list_sort_in_place(ptr, ptr, ptr, ptr)")
	lines.append("declare void @msrt_map_add(ptr, ptr, ptr, ptr, ptr)")
	lines.append("declare void @msrt_map_add_take(ptr, ptr, ptr, ptr, ptr, ptr)")
	lines.append("declare i8 @msrt_map_get(ptr, ptr, ptr, ptr, ptr)")
	lines.append("declare i8 @msrt_map_contains(ptr, ptr, ptr, ptr)")
	lines.append("declare void @msrt_map_clear(ptr, ptr, ptr)")
	lines.append("declare void @msrt_map_clear_take(ptr, ptr, ptr, ptr)")
	lines.append("declare void @msrt_map_remove(ptr, ptr, ptr, ptr)")
	lines.append("declare void @msrt_map_remove_take(ptr, ptr, ptr, ptr, ptr)")
	lines.append("declare ptr @msrt_map_get_ptr(ptr, ptr, ptr, ptr)")
	lines.append("declare void @msrt_map_copy(ptr, ptr, ptr, ptr)")
	lines.append("declare void @msrt_map_keys(ptr, ptr, ptr, ptr)")
	lines.append("declare void @msrt_map_values(ptr, ptr, ptr, ptr)")
	lines.append("declare void @msrt_string_free(ptr)")
	lines.append("declare void @msrt_bytes_drop(ptr)")
	lines.append("declare void @msrt_list_drop(ptr, ptr)")
	lines.append("declare void @msrt_list_free_raw(ptr)")
	lines.append("declare void @msrt_map_drop(ptr, ptr, ptr)")
	lines.append("declare void @msrt_obj_drop(ptr)")
	lines.append("declare void @msrt_slot_copy(ptr, ptr, ptr)")
	lines.append("declare void @msrt_slot_drop(ptr, ptr)")
	lines.append("@msrt_desc_int = external constant %MsTypeDesc")
	lines.append("@msrt_desc_bool = external constant %MsTypeDesc")
	lines.append("@msrt_desc_string = external constant %MsTypeDesc")
	lines.append("@msrt_desc_bytes = external constant %MsTypeDesc")
	lines.append("@msrt_desc_float = external constant %MsTypeDesc")
	lines.append("@msrt_desc_float32 = external constant %MsTypeDesc")
}

export type PreludeEntry {
	sym, line String
}

// Precomputes the prelude type definitions and `(bare_sym, decl_line)` pairs once per
// multi-CGU compilation so each CGU emits referenced declarations in O(1) per entry.
fn build_prelude_table(uses_runtime Bool) List[PreludeEntry] {
	var all = List[String]()
	emit_llvm_prelude_decls(uses_runtime, all)

	var table = List[PreludeEntry]()

	for line in all {
		if line.starts_with("%") {
			table.append(PreludeEntry("", line.clone()))
			continue
		}

		at := line.index_of("@")

		if at == null {
			table.append(PreludeEntry("", line.clone()))
			continue
		}

		rest := line.slice(at + 1, line.length())
		paren := rest.index_of("(")
		space := rest.index_of(" ")
		var end = rest.length()
		if paren != null and paren < end { end = paren }
		if space != null and space < end { end = space }
		table.append(PreludeEntry(rest.slice(0, end), line.clone()))
	}

	return table
}

// Emits only the prelude type definitions and referenced `@symbol` declarations for a
// multi-CGU unit so per-file units do not repeat ~130 unused runtime `declare`s.
fn emit_llvm_prelude_decls_from_syms(
	table &List[PreludeEntry], syms &IrSymIndex, var lines &List[String]
) Void {
	for entry in table {
		if entry.sym.is_empty() or syms.all.contains(entry.sym) {
			lines.append(entry.line.clone())
		}
	}
}

fn emit_native_closure_helpers(
	syms &IrSymIndex, always Bool, var lines &List[String]
) Void {
	if (
		not always and not syms.has_native_closure
		and not syms.all.contains(".ms_cmp_str")
	) {
		return
	}

	if always or syms.all.contains(".ms_native_closure_drop") {
		lines.append("define internal void @.ms_native_closure_drop(ptr %obj) {")
		lines.append("  %epp = getelementptr i8, ptr %obj, i64 32")
		lines.append("  %ep = load ptr, ptr %epp")
		lines.append("  %epi = ptrtoint ptr %ep to i64")
		lines.append("  %eb = and i64 %epi, 1")
		lines.append("  %eh = icmp ne i64 %eb, 0")
		lines.append("  br i1 %eh, label %drop_env, label %done")
		lines.append("drop_env:")
		lines.append("  %eo = sub i64 %epi, 17")
		lines.append("  %eop = inttoptr i64 %eo to ptr")
		lines.append("  call void @msrt_obj_drop(ptr %eop)")
		lines.append("  br label %done")
		lines.append("done:")
		lines.append("  call void @msrt_free(ptr %obj)")
		lines.append("  ret void")
		lines.append("}")
	}

	if always or syms.all.contains(".ms_native_closure_run") {
		lines.append("define internal i64 @.ms_native_closure_run(ptr %obj, i64 %id) {")
		lines.append("  %fpp = getelementptr i8, ptr %obj, i64 24")
		lines.append("  %fp = load ptr, ptr %fpp")
		lines.append("  %epp = getelementptr i8, ptr %obj, i64 32")
		lines.append("  %ep_raw = load ptr, ptr %epp")
		lines.append("  %epi = ptrtoint ptr %ep_raw to i64")
		lines.append("  %epm = and i64 %epi, -2")
		lines.append("  %ep = inttoptr i64 %epm to ptr")
		lines.append("  %r = call i64 %fp(ptr %ep, i64 %id)")
		lines.append("  ret i64 %r")
		lines.append("}")
	}

	if always or syms.all.contains(".ms_native_closure_run_pair") {
		lines.append(
			"define internal i8 @.ms_native_closure_run_pair(ptr %obj, i64 %a0, i64 %a1, i64 %b0, i64 %b1) {"
		)
		lines.append("  %fpp = getelementptr i8, ptr %obj, i64 24")
		lines.append("  %fp = load ptr, ptr %fpp")
		lines.append("  %epp = getelementptr i8, ptr %obj, i64 32")
		lines.append("  %ep_raw = load ptr, ptr %epp")
		lines.append("  %epi = ptrtoint ptr %ep_raw to i64")
		lines.append("  %epm = and i64 %epi, -2")
		lines.append("  %ep = inttoptr i64 %epm to ptr")
		lines.append("  %ap = inttoptr i64 %a0 to ptr")
		lines.append("  %as0 = insertvalue %MsString undef, ptr %ap, 0")
		lines.append("  %as = insertvalue %MsString %as0, i64 %a1, 1")
		lines.append("  %bp = inttoptr i64 %b0 to ptr")
		lines.append("  %bs0 = insertvalue %MsString undef, ptr %bp, 0")
		lines.append("  %bs = insertvalue %MsString %bs0, i64 %b1, 1")
		lines.append("  %r = call i1 %fp(ptr %ep, %MsString %as, %MsString %bs)")
		lines.append("  %rb = zext i1 %r to i8")
		lines.append("  ret i8 %rb")
		lines.append("}")
	}

	if always or syms.all.contains(".ms_native_closure_run_entry") {
		lines.append(
			"define internal i8 @.ms_native_closure_run_entry(ptr %obj, i64 %a0, i64 %a1, i64 %b0, i64 %b1, i8 %dir, i8 %link) {"
		)
		lines.append("  %fpp = getelementptr i8, ptr %obj, i64 24")
		lines.append("  %fp = load ptr, ptr %fpp")
		lines.append("  %epp = getelementptr i8, ptr %obj, i64 32")
		lines.append("  %ep_raw = load ptr, ptr %epp")
		lines.append("  %epi = ptrtoint ptr %ep_raw to i64")
		lines.append("  %epm = and i64 %epi, -2")
		lines.append("  %ep = inttoptr i64 %epm to ptr")
		lines.append("  %ap = inttoptr i64 %a0 to ptr")
		lines.append("  %as0 = insertvalue %MsString undef, ptr %ap, 0")
		lines.append("  %as = insertvalue %MsString %as0, i64 %a1, 1")
		lines.append("  %bp = inttoptr i64 %b0 to ptr")
		lines.append("  %bs0 = insertvalue %MsString undef, ptr %bp, 0")
		lines.append("  %bs = insertvalue %MsString %bs0, i64 %b1, 1")
		lines.append("  %db = icmp ne i8 %dir, 0")
		lines.append("  %lb = icmp ne i8 %link, 0")
		lines.append(
			"  %r = call i1 %fp(ptr %ep, %MsString %as, %MsString %bs, i1 %db, i1 %lb)"
		)
		lines.append("  %rb = zext i1 %r to i8")
		lines.append("  ret i8 %rb")
		lines.append("}")
	}

	if always or syms.all.contains(".ms_cmp_str") {
		lines.append("define internal i64 @.ms_cmp_str(ptr %env, ptr %a, ptr %b) {")
		lines.append("  %r = call i64 @msrt_string_compare(ptr %a, ptr %b)")
		lines.append("  ret i64 %r")
		lines.append("}")
	}
}

fn runtime_declared_set() Map[String, Bool] {
	var declared = Map[String, Bool]()
	for rt_sym in [
		"exit", "msrt_alloc", "msrt_free", "msrt_start", "msrt_post_int_overflow",
		"msrt_post_int_range", "msrt_post_index", "msrt_post_list_index",
		"msrt_post_div_zero", "msrt_post_div_overflow", "msrt_post_rem_zero",
		"msrt_io_write_stdout_end", "msrt_io_write_stderr", "msrt_int_to_string",
		"msrt_uint_to_string", "msrt_float_to_string", "msrt_float32_to_string",
		"msrt_string_concat", "msrt_string_append", "msrt_string_extend",
		"msrt_string_close", "msrt_string_eq", "msrt_string_hash", "msrt_string_length",
		"msrt_string_scalar_text", "msrt_string_is_empty", "msrt_string_clone",
		"msrt_string_contains", "msrt_string_starts_with", "msrt_string_ends_with",
		"msrt_string_slice", "msrt_string_view", "msrt_string_view_bytes",
		"msrt_string_to_bytes", "msrt_string_split", "msrt_string_split_view_into",
		"msrt_string_split_at", "msrt_string_line_at", "msrt_string_replace",
		"msrt_string_trim", "msrt_string_parse_int", "msrt_string_lines",
		"msrt_string_scalar_at", "msrt_string_last_index_of", "msrt_string_repeat",
		"msrt_string_compare", "msrt_string_scalar_length", "msrt_string_index_of",
		"msrt_string_lower", "msrt_bytes_copy", "msrt_bytes_decode_utf8",
		"msrt_bytes_index_of_byte", "msrt_bytes_view", "ms_list_extend_grow",
		"ms_list_reserve", "msrt_list_join_fast", "msrt_list_clone", "msrt_list_extend",
		"msrt_list_remove", "msrt_list_remove_take", "msrt_list_splice",
		"msrt_list_splice_take", "msrt_list_insert", "msrt_list_repeat",
		"msrt_list_sort_ints", "msrt_list_sort_in_place", "msrt_map_add",
		"msrt_map_add_take", "msrt_map_get", "msrt_map_contains", "msrt_map_clear",
		"msrt_map_clear_take", "msrt_map_remove", "msrt_map_remove_take",
		"msrt_map_get_ptr", "msrt_map_copy", "msrt_map_keys", "msrt_map_values",
		"msrt_string_free", "msrt_bytes_drop", "msrt_list_drop", "msrt_list_free_raw",
		"msrt_map_drop", "msrt_obj_drop", "msrt_slot_copy", "msrt_slot_drop"
	] {
		declared[rt_sym] = true
	}
	return declared
}

// The LLVM parameter types of extern `f` from its first `count` parameters (every one
// for a function that is not variadic), then the descriptors a native takes after them.
fn extern_param_types(
	ctx &EmitCtx, module &MirModule, f &MirFunc, kinds &List[Int], count Int
) List[String] {
	var ptys = List[String]()
	limit := described_count(kinds, f.ret_type)
	var ki = 0

	for p in 0..count {
		pty := f.local_types[p]
		is_var := p < f.param_is_var.length().to_int_wrapping() and f.param_is_var[p]

		while (ki < limit and (kinds[ki] == NS_VALUE_DESC or kinds[ki] == NS_SHAPE)) {
			ptys.append("ptr")
			ki += 1
		}

		raw_record := is_raw_record(kinds, ki, limit, pty)
		span := kind_span(module, kinds, ki, limit, pty)
		by_address := (
			ki < limit and (kinds[ki] == NS_ADDR_MUT or kinds[ki] == NS_ADDR_IN)
		)
		ki += span

		if raw_record {
			st := module.structs[(pty - MIR_TY_STRUCT_BASE).to_int()]
			for fty in st.field_types {
				ptys.extend(raw_pair_types(ctx, module, fty))
			}
		} else if by_address {
			ptys.append("ptr")
		} else if is_var {
			ptys.append("ptr")
		} else if (
			is_word(module, pty) or is_unit_enum(module, pty)
			or is_int_record(module, pty)
		) {
			ptys.append("i64")
		} else if is_extern_direct(pty) {
			ptys.append(
				if pty == MIR_TY_BOOL {
					f"i8{ext_attr(pty)}"
				} else {
					f"{llvm_ty_ctx(ctx, module, pty)}{ext_attr(pty)}"
				}
			)
		} else if pty >= MIR_TY_NULLABLE_BASE {
			inner_id := pty - MIR_TY_NULLABLE_BASE

			if inner_id >= MIR_TY_FN_BASE and inner_id < MIR_TY_RESULT_BASE {
				ptys.append("ptr")
			} else {
				ptys.append("i8")

				if is_extern_direct(inner_id) {
					ptys.append(
						if inner_id == MIR_TY_BOOL {
							"i8"
						} else {
							llvm_ty_ctx(ctx, module, inner_id)
						}
					)
				} else if (
					is_int_record(module, inner_id) or is_unit_enum(module, inner_id)
				) {
					ptys.append("i64")
				} else {
					ptys.append("ptr")
				}
			}
		} else {
			ptys.append("ptr")
		}
	}

	while ki < limit and (kinds[ki] == NS_VALUE_DESC or kinds[ki] == NS_SHAPE) {
		ptys.append("ptr")
		ki += 1
	}

	return ptys
}

fn emit_extern_func_decl(
	ctx &EmitCtx, module &MirModule, f &MirFunc, base_declared &Map[String, Bool],
	var declared &Map[String, Bool], var lines &List[String]
) Void {
	if f.c_indirect { return }

	kinds := described_kinds(module, f.name)
	symbol := if kinds.is_empty() {
		f.name.clone()
	} else {
		native_symbol(f.name)
	}
	if (
		base_declared.contains(symbol) or declared.contains(symbol)
		or (kinds.is_empty() and f.name.contains("__"))
	) {
		return
	}

	declared[symbol.clone()] = true

	if c_sig_needed(module, f) {
		lines.append(c_declare(ctx, module, f, symbol))
		return
	}

	var ptys = extern_param_types(
		ctx, module, f, kinds,
		if f.variadic { f.nfixed } else { f.param_count.to_int() }
	)
	var rty_s = "void"

	if f.ret_type == MIR_TY_VOID {
		rty_s = "void"
	} else if is_extern_direct(f.ret_type) {
		rty_s = if f.ret_type == MIR_TY_BOOL {
			"i8"
		} else {
			llvm_ty_ctx(ctx, module, f.ret_type)
		}
	} else if is_word(module, f.ret_type) {
		rty_s = "i64"
	} else if mir_is_result(f.ret_type) {
		rty_s = "i8"
		if (
			mir_result_ok(module, f.ret_type) != MIR_TY_VOID
			or result_has_out_slot(kinds)
		) {
			ptys.append("ptr")
		}
		if not result_in_place(kinds) {
			ptys.append("ptr")
		}
	} else if f.ret_type >= MIR_TY_NULLABLE_BASE {
		rty_s = "i8"
		ptys.append("ptr")
	} else {
		rty_s = "void"
		ptys.append("ptr")
	}

	if f.variadic {
		ptys.append("...")
	}
	lines.append(f"declare {rty_s} @{symbol}({ptys.join(", ")})")
}

fn emit_mir_func_decl(
	ctx &EmitCtx, module &MirModule, f_idx Int, var lines &List[String]
) Void {
	f := module.funcs[f_idx]
	params := (0..f.param_count.to_int()).map(
		p => if p < f.param_is_var.length().to_int_wrapping() and f.param_is_var[
			p
		] {
			"ptr"
		} else {
			field_ty(ctx, module, f.local_types[p])
		}
	)
	lines.append(
		f"declare {llvm_ty_ctx(ctx, module, f.ret_type)} {ctx_fn_sym(ctx, module, f_idx)}({params.join(", ")})"
	)
}

fn emit_entry_point(
	ctx &EmitCtx, module &MirModule, main_ret UInt32, dbg_on Bool,
	var lines &List[String]
) Void {
	if module.uses_runtime {
		lines.append("define internal i64 @ms_entry_thunk() {")

		if main_ret == MIR_TY_VOID {
			lines.append("  call void @ms_fn_main()")
			lines.append("  ret i64 0")
		} else if mir_is_result(main_ret) {
			rty := llvm_ty_ctx(ctx, module, main_ret)
			ok_id := mir_result_ok(module, main_ret)
			err_id := mir_result_err(module, main_ret)
			lines.append(f"  %r = call {rty} @ms_fn_main()")
			lines.append(f"  %ok = extractvalue {rty} %r, 0")
			lines.append("  br i1 %ok, label %main_ok, label %main_err")
			lines.append("main_ok:")

			if ok_id == MIR_TY_VOID {
				lines.append("  ret i64 0")
			} else if ok_id >= MIR_TY_NULLABLE_BASE {
				nty := llvm_ty_ctx(ctx, module, ok_id)
				lines.append(f"  %nv = extractvalue {rty} %r, 1")
				lines.append(f"  %has = extractvalue {nty} %nv, 0")
				lines.append(f"  %val = extractvalue {nty} %nv, 1")
				lines.append("  %sel = select i1 %has, i64 %val, i64 0")
				lines.append("  ret i64 %sel")
			} else {
				lines.append(f"  %val = extractvalue {rty} %r, 1")
				lines.append("  ret i64 %val")
			}

			lines.append("main_err:")
			lines.append(f"  %err = extractvalue {rty} %r, 2")
			lines.append("  %pp = alloca %MsString")
			lines.append("  %ep = alloca %MsString")
			lines.append("  %np = alloca %MsString")
			lines.append(
				f"  store %MsString \{ ptr @.ms_err_prefix, i64 {STATIC_STR_TAG + 7} \}, ptr %pp"
			)

			if module.error_struct_ty != 0 and err_id == module.error_struct_ty {
				lines.append(
					f"  %emsg = extractvalue {llvm_ty_ctx(ctx, module, err_id)} %err, 0"
				)
				lines.append("  store %MsString %emsg, ptr %ep")
			} else if err_id == MIR_TY_STRING {
				lines.append("  store %MsString %err, ptr %ep")
			} else {
				lines.append("  store %MsString zeroinitializer, ptr %ep")
			}

			lines.append(
				f"  store %MsString \{ ptr @.ms_err_nl, i64 {STATIC_STR_TAG + 1} \}, ptr %np"
			)
			lines.append("  call void @msrt_io_write_stderr(ptr %pp)")
			lines.append("  call void @msrt_io_write_stderr(ptr %ep)")
			lines.append("  call void @msrt_io_write_stderr(ptr %np)")
			lines.append("  ret i64 1")
		} else if main_ret >= MIR_TY_NULLABLE_BASE {
			nty := llvm_ty_ctx(ctx, module, main_ret)
			lines.append(f"  %nv = call {nty} @ms_fn_main()")
			lines.append(f"  %has = extractvalue {nty} %nv, 0")
			lines.append(f"  %val = extractvalue {nty} %nv, 1")
			lines.append("  %sel = select i1 %has, i64 %val, i64 0")
			lines.append("  ret i64 %sel")
		} else {
			lines.append("  %r = call i64 @ms_fn_main()")
			lines.append("  ret i64 %r")
		}

		lines.append("}")
		lines.append("")

		tbl_ptr := if dbg_on { "@ms_tables" } else { "null" }
		lines.append("define i32 @main(i32 %argc, ptr %argv) {")
		lines.append(
			f"  %code = call i32 @msrt_start(ptr @ms_entry_thunk, ptr {tbl_ptr}, i32 %argc, ptr %argv)"
		)
		lines.append("  ret i32 %code")
		lines.append("}")
		return
	}

	lines.append("define i32 @main(i32 %argc, ptr %argv) {")

	if main_ret == MIR_TY_VOID {
		lines.append("  call void @ms_fn_main()")
		lines.append("  ret i32 0")
	} else if main_ret >= MIR_TY_NULLABLE_BASE {
		nty := llvm_ty_ctx(ctx, module, main_ret)
		lines.append(f"  %nv = call {nty} @ms_fn_main()")
		lines.append(f"  %has = extractvalue {nty} %nv, 0")
		lines.append(f"  %val = extractvalue {nty} %nv, 1")
		lines.append("  %sel = select i1 %has, i64 %val, i64 0")
		lines.append("  %code = trunc i64 %sel to i32")
		lines.append("  ret i32 %code")
	} else {
		lines.append("  %r = call i64 @ms_fn_main()")
		lines.append("  %code = trunc i64 %r to i32")
		lines.append("  ret i32 %code")
	}

	lines.append("}")
}

fn emit_debug_tables_and_cu(
	module &MirModule, var dbg &DebugMeta, table_sym &String, emit_single_set Bool,
	local_files &List[Int], fallback_cu_file &String, var lines &List[String]
) Void {
	if dbg.str_len == 0 {
		void dbg.intern_str("")
	}

	// A function entry has no end: the lookup takes the last entry at or below the
	// address, so code after a unit's last function (the runtime, which links after the
	// program) would be named after it. An empty function emitted last ends that
	// function: its entry has size 0, so no address resolves to it. It returns the
	// address of the tables so no two units' ends are identical code, which the linker
	// would fold.
	if dbg.enabled and not dbg.func_entries.is_empty() {
		end_sym := f"{table_sym}_end"
		lines.append(
			f"define internal i64 {end_sym}() noinline nounwind \{ ret i64 ptrtoint (ptr {table_sym} to i64) \}"
		)
		(dbg.func_entries.append(
			f"  %MsFuncEntry \{ ptr {end_sym}, i32 0, i32 0, i32 0, i32 0 \}"
		))
	}

	lines.append("")
	lines.append("%MsFuncEntry = type { ptr, i32, i32, i32, i32 }")
	lines.append("%MsLineEntry = type { ptr, i32, i32 }")
	lines.append(
		"%MsTables = type { i32, i32, ptr, i64, ptr, i64, ptr, i64, ptr, ptr, i64 }"
	)
	lines.append(
		f"@.ms_tbl_strs = private constant [{dbg.str_len} x i8] c\"{dbg.str_bytes.join("")}\""
	)

	nf := dbg.func_entries.length()
	nl := dbg.line_entries.length()
	var f_ptr = "null"

	if nf > 0 {
		lines.append(
			f"@.ms_tbl_funcs = private constant [{nf} x %MsFuncEntry] [\n{dbg.func_entries.join(",\n")}\n]"
		)
		f_ptr = "@.ms_tbl_funcs"
	}

	var l_ptr = "null"

	if nl > 0 {
		lines.append(
			f"@.ms_tbl_lines = private constant [{nl} x %MsLineEntry] [\n{dbg.line_entries.join(",\n")}\n]"
		)
		l_ptr = "@.ms_tbl_lines"
	}

	// ABI 3 adds the inlined callees; a unit with none keeps ABI 2.
	ns := dbg.scope_entries.length()
	var abi = 2
	var ls_ptr = "null"
	var sc_ptr = "null"

	if ns > 0 {
		abi = 3
		lines.append("%MsScopeEntry = type { i32, i32, i32, i32 }")
		lines.append(
			f"@.ms_tbl_lscopes = private constant [{nl} x i32] [{dbg.line_scopes.map(k => f"i32 {k}").join(", ")}]"
		)
		lines.append(
			f"@.ms_tbl_scopes = private constant [{ns} x %MsScopeEntry] [\n{dbg.scope_entries.join(",\n")}\n]"
		)
		ls_ptr = "@.ms_tbl_lscopes"
		sc_ptr = "@.ms_tbl_scopes"
	}

	tlink := if emit_single_set { "private " } else { "" }
	lines.append(
		f"{table_sym} = {tlink}constant %MsTables \{ i32 {abi}, i32 0, ptr {f_ptr}, i64 {nf}, ptr {l_ptr}, i64 {nl}, ptr @.ms_tbl_strs, i64 {dbg.str_len}, ptr {ls_ptr}, ptr {sc_ptr}, i64 {ns} \}"
	)
	if emit_single_set {
		lines.append(
			f"@ms_tables = private constant \{ i32, i32, [1 x ptr] \} \{ i32 4, i32 1, [1 x ptr] [ ptr {table_sym} ] \}"
		)
	}
	lines.append("")
	lines.append("!llvm.dbg.cu = !{!0}")
	lines.append("!llvm.module.flags = !{!2}")
	lines.append(
		"!0 = distinct !DICompileUnit(language: DW_LANG_C99, file: !1, producer: \"ms\", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)"
	)

	f0 := if not local_files.is_empty() {
		dbg_quote(module.source_files[local_files[0]])
	} else {
		dbg_quote(fallback_cu_file)
	}
	lines.append(f"!1 = !DIFile(filename: \"{f0}\", directory: \"\")")
	lines.append("!2 = !{i32 2, !\"Debug Info Version\", i32 3}")
	lines.append("!3 = !{}")
	lines.append("!4 = !DISubroutineType(types: !3)")

	for li in 0..local_files.length().to_int_wrapping() {
		fp := dbg_quote(module.source_files[local_files[li]])
		lines.append(f"!{5 + li} = !DIFile(filename: \"{fp}\", directory: \"\")")
	}

	lines.append_all(dbg.nodes.clone())
}

export fn emit_llvm_ir(module &MirModule) String {
	ctx := emit_ctx_single_indexed(
		build_fn_name_to_idx(module), collect_boxed_ifaces(module)
	)
	dbg_on := module.uses_runtime and not module.source_files.is_empty()
	var dbg = DebugMeta(
		enabled: dbg_on, next_id: (5 + module.source_files.length()).to_uint32() or 5,
		nodes: [], loc_cache: Map[String, UInt32](), str_offsets: Map[String, UInt32](),
		str_bytes: [], str_len: 0, func_entries: [], line_entries: [], line_scopes: [],
		scope_entries: [], site_seq: 0
	)
	var lines = List[String]()
	emit_llvm_prelude_decls(module.uses_runtime, lines)

	for st in module.structs {
		if st.is_iface { continue }

		ftys := (0..st.field_types.length().to_int_wrapping()).map(
			fi => if fi < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[
				fi
			] {
				"ptr"
			} else {
				field_ty(ctx, module, st.field_types[fi])
			}
		)
		lines.append(f"%struct.{st.name} = type \{ {ftys.join(", ")} \}")
	}

	for en in module.enums {
		var parts = ["i64"]
		for ft in en.flat_field_types {
			parts.append(llvm_ty_ctx(ctx, module, ft))
		}
		lines.append(f"%enum.{en.name} = type \{ {parts.join(", ")} \}")
	}

	var any_boxed = false

	for ei in 0..module.enums.length().to_int_wrapping() {
		en := module.enums[ei]
		if not en.boxed { continue }

		any_boxed = true

		// One static block for each case without fields, so building it allocates
		// nothing.
		for ci in 0..en.case_names.length().to_int_wrapping() {
			stop := if ci + 1 < en.case_flat_offsets.length().to_int_wrapping() {
				en.case_flat_offsets[ci + 1].to_int()
			} else {
				en.flat_field_types.length().to_int_wrapping()
			}
			if stop != en.case_flat_offsets[ci].to_int() { continue }

			lines.append(
				f"@.enum_unit.{ei}.{ci} = private unnamed_addr constant \{ i64 \} \{ i64 {ci} \}"
			)
		}
	}

	if not module.boxed_opts.is_empty() { any_boxed = true }

	// The libc allocator, declared only for a program without the runtime: otherwise
	// `malloc` and `free` are the program's own externs, if it declares them.
	libc_allocator := any_boxed and not module.uses_runtime

	if libc_allocator {
		lines.append("declare ptr @malloc(i64)")  // allocator: the libc fallback of a program without the runtime
		lines.append("declare void @free(ptr)")  // allocator: the libc fallback of a program without the runtime
	}

	if module.uses_runtime {
		lines.append(
			"@.ms_err_prefix = private unnamed_addr constant [7 x i8] c\"error: \""
		)
		lines.append("@.ms_err_nl = private unnamed_addr constant [1 x i8] c\"\\0A\"")
		emit_native_closure_helpers(IrSymIndex(), true, lines)
		lines.extend(probe_definitions(module))
		lines.append(
			"@.desc_i8 = private unnamed_addr constant %MsTypeDesc { i32 1, i32 1, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr null, ptr null }"
		)
		lines.append(
			"@.desc_i16 = private unnamed_addr constant %MsTypeDesc { i32 2, i32 2, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr null, ptr null }"
		)
		lines.append(
			"@.desc_i32 = private unnamed_addr constant %MsTypeDesc { i32 4, i32 4, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr null, ptr null }"
		)

		var shape_eq_hash = List[UInt32]()

		for si in 0..module.structs.length().to_int_wrapping() {
			st := module.structs[si]
			sty := MIR_TY_STRUCT_BASE + (si.to_uint32() or 0)
			needs_shape_eh := (
				not st.is_iface and not st.is_foreign
				and (st.is_word or struct_needs_drop(module, si))
				and (st.eq_hook_fn == 0 or st.hash_hook_fn == 0)
			)
			if needs_shape_eh {
				shape_eq_hash.append(sty)
			}

			eq_sym := if st.eq_hook_fn != 0 {
				f"@ms_fn_{module.funcs[st.eq_hook_fn.to_int() - 1].name}"
			} else if needs_shape_eh {
				f"@.eq_ty.{sty}"
			} else {
				"null"
			}
			hash_sym := if st.hash_hook_fn != 0 {
				f"@ms_fn_{module.funcs[st.hash_hook_fn.to_int() - 1].name}"
			} else if needs_shape_eh {
				f"@.hash_ty.{sty}"
			} else {
				"null"
			}

			if st.is_iface {
				idrop := f"__iface_drop_{si}"
				icopy := f"__iface_copy_{si}"

				if (
					ctx_has_mir_func(ctx, module, idrop)
					and ctx_has_mir_func(ctx, module, icopy)
				) {
					lines.append(
						f"@.desc_struct.{si} = private unnamed_addr constant %MsTypeDesc \{ i32 16, i32 8, i32 10, i32 0, ptr null, ptr null, ptr @ms_fn_{idrop}, ptr @ms_fn_{icopy}, ptr null, ptr null \}"
					)
				} else {
					lines.append(
						f"@.desc_struct.{si} = private unnamed_addr constant %MsTypeDesc \{ i32 16, i32 8, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr null, ptr null \}"
					)
				}
			} else if st.is_foreign {
				// A C pointer: copied as plain bytes, never dropped.
				lines.append(
					f"@.desc_struct.{si} = private unnamed_addr constant %MsTypeDesc \{ i32 8, i32 8, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr {eq_sym}, ptr {hash_sym} \}"
				)
			} else if st.is_word {
				lines.append(
					f"@.desc_struct.{si} = private unnamed_addr constant %MsTypeDesc \{ i32 8, i32 8, i32 5, i32 0, ptr null, ptr null, ptr null, ptr null, ptr {eq_sym}, ptr {hash_sym} \}"
				)
			} else if struct_needs_drop(module, si) {
				lines.append(
					f"@.desc_struct.{si} = private unnamed_addr constant %MsTypeDesc \{ i32 ptrtoint (ptr getelementptr (%struct.{st.name}, ptr null, i32 1) to i32), i32 8, i32 10, i32 0, ptr null, ptr null, ptr @.drop_struct.{si}, ptr @.copy_struct.{si}, ptr {eq_sym}, ptr {hash_sym} \}"
				)
			} else {
				lines.append(
					f"@.desc_struct.{si} = private unnamed_addr constant %MsTypeDesc \{ i32 ptrtoint (ptr getelementptr (%struct.{st.name}, ptr null, i32 1) to i32), i32 8, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr {eq_sym}, ptr {hash_sym} \}"
				)
			}
		}

		for ei in 0..module.enums.length().to_int_wrapping() {
			en := module.enums[ei]
			ety := MIR_TY_ENUM_BASE + (ei.to_uint32() or 0)
			ename := en.name
			esize := if en.boxed {
				"8"
			} else {
				f"ptrtoint (ptr getelementptr (%enum.{ename}, ptr null, i32 1) to i32)"
			}
			needs_drop := enum_needs_drop(module, ei)
			needs_shape_eh := (
				needs_drop and (en.eq_hook_fn == 0 or en.hash_hook_fn == 0)
			)
			if needs_shape_eh {
				shape_eq_hash.append(ety)
			}

			eq_sym := if en.eq_hook_fn != 0 {
				f"@ms_fn_{module.funcs[en.eq_hook_fn.to_int() - 1].name}"
			} else if needs_shape_eh {
				f"@.eq_ty.{ety}"
			} else {
				"null"
			}
			hash_sym := if en.hash_hook_fn != 0 {
				f"@ms_fn_{module.funcs[en.hash_hook_fn.to_int() - 1].name}"
			} else if needs_shape_eh {
				f"@.hash_ty.{ety}"
			} else {
				"null"
			}

			if needs_drop {
				lines.append(
					f"@.desc_enum.{ei} = private unnamed_addr constant %MsTypeDesc \{ i32 {esize}, i32 8, i32 10, i32 0, ptr null, ptr null, ptr @.drop_enum.{ei}, ptr @.copy_enum.{ei}, ptr {eq_sym}, ptr {hash_sym} \}"
				)
			} else {
				lines.append(
					f"@.desc_enum.{ei} = private unnamed_addr constant %MsTypeDesc \{ i32 {esize}, i32 8, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr {eq_sym}, ptr {hash_sym} \}"
				)
			}
		}

		emit_drop_glue_funcs(ctx, module, lines)

		for li in 0..module.list_elems.length().to_int_wrapping() {
			ed := ctx_type_desc_sym(ctx, module, module.list_elems[li])
			lines.append(
				f"@.desc_list.{li} = private unnamed_addr constant %MsTypeDesc \{ i32 24, i32 8, i32 7, i32 0, ptr {ed}, ptr null, ptr null, ptr null, ptr null, ptr null \}"
			)
		}

		for mi in 0..module.map_keys.length().to_int_wrapping() {
			kd := ctx_type_desc_sym(ctx, module, module.map_keys[mi])
			vd := ctx_type_desc_sym(ctx, module, module.map_vals[mi])
			lines.append(
				f"@.desc_map.{mi} = private unnamed_addr constant %MsTypeDesc \{ i32 56, i32 8, i32 8, i32 0, ptr {kd}, ptr {vd}, ptr null, ptr null, ptr null, ptr null \}"
			)
		}

		var shape_types = List[UInt32]()
		var shape_seen = Set[UInt32]()

		for sf in module.funcs {
			if sf.blocks.is_empty() { continue }

			for si in 0..sf.ops.length().to_int_wrapping() {
				if sf.ops[si] != MOP_CALL { continue }

				callee := module.funcs[sf.a[si].to_int()]
				if not callee.is_extern { continue }
				if not takes_shape(described_kinds(module, callee.name)) { continue }

				st := shape_type_of(module, callee, sf.tys[si])

				if not shape_seen.contains(st) {
					shape_seen.add(st)
					shape_types.append(st)
				}
			}
		}

		for ty in shape_eq_hash {
			if not shape_seen.contains(ty) {
				shape_seen.add(ty)
				shape_types.append(ty)
			}
		}

		var opt_descs = Map[UInt32, Layout]()
		var ctors = Map[UInt32, Bool]()
		var wrappers = Set[String]()
		for st in shape_types {
			shape_table_ir_ctx(ctx, module, st, opt_descs, ctors, wrappers, lines)
		}
		if not ctors.is_empty() {
			lines.append(
				"declare i8 @msstd_json_parse_tree(ptr, i8, i64, i8, i64, i8, i64, ptr, ptr, ptr, ptr)"
			)
		}

		if not shape_eq_hash.is_empty() {
			lines.append("declare i8 @msstd_value_equals(ptr, ptr, ptr)")
			lines.append("declare i64 @msstd_value_hash(ptr, ptr)")

			for ty in shape_eq_hash {
				sh := ctx_shape_sym(ctx, module, ty)
				lines.append(f"define private i8 @.eq_ty.{ty}(ptr %a, ptr %b) \{")
				lines.append(
					f"  %r = call i8 @msstd_value_equals(ptr {sh}, ptr %a, ptr %b)"
				)
				lines.append("  ret i8 %r")
				lines.append("}")
				lines.append(f"define private i64 @.hash_ty.{ty}(ptr %a) \{")
				lines.append(f"  %r = call i64 @msstd_value_hash(ptr {sh}, ptr %a)")
				lines.append("  ret i64 %r")
				lines.append("}")
			}
		}

		for ot in opt_descs.keys() {
			l := opt_descs[ot]
			lines.append(
				f"@.desc_opt.{ot} = private unnamed_addr constant %MsTypeDesc \{ i32 {l.size}, i32 {l.align}, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr null, ptr null \}"
			)
		}

		lines.append("@.ms_nl_bytes = private unnamed_addr constant [1 x i8] c\"\\0A\"")

		nl_tag := STATIC_STR_TAG + 1
		lines.append(
			f"@.ms_nl = private unnamed_addr constant %MsString \{ ptr @.ms_nl_bytes, i64 {nl_tag} \}"
		)

		for f_idx in 0..module.funcs.length().to_int_wrapping() {
			f := module.funcs[f_idx]

			for s_idx in 0..f.strings.length().to_int_wrapping() {
				s := f.strings[s_idx]
				n := s.view_bytes().length()
				esc := llvm_escape_bytes(s)
				lines.append(
					f"@.str.{f_idx}.{s_idx} = private unnamed_addr constant [{n} x i8] c\"{esc}\""
				)
			}

			for k in 0..f.list_consts.length().to_int_wrapping() {
				items := f.list_consts[k].map(v => f"i64 {v}").join(", ")
				lines.append(
					f"@.lc.{f_idx}.{k} = private unnamed_addr constant [{f.list_consts[k].length()} x i64] [{items}]"
				)
			}
		}
	}

	emit_iface_vtables(ctx, module, lines)
	lines.append("")

	var has_main = false
	var main_ret UInt32 = MIR_TY_VOID
	base_declared := runtime_declared_set()
	var declared = Map[String, Bool]()

	if libc_allocator {
		declared["malloc"] = true
		declared["free"] = true
	}

	for f_idx in 0..module.funcs.length().to_int_wrapping() {
		f := module.funcs[f_idx]

		if f.is_extern {
			emit_extern_func_decl(ctx, module, f, base_declared, declared, lines)
			continue
		}

		if f.blocks.is_empty() { continue }

		if f.name == "main" {
			has_main = true
			main_ret = f.ret_type
		}

		emit_func_with_dbg(ctx, module, f, f_idx, f_idx, dbg, lines)
	}

	if has_main {
		emit_entry_point(ctx, module, main_ret, dbg.enabled, lines)
	}

	if module.uses_runtime {
		emit_type_descs(ctx, module, lines)

		var syms = IrSymIndex()
		syms.scan_lines(lines, 0)
		emit_scalar_cmps(syms, lines)
		emit_sort_thunks(ctx, module, syms, lines)
		emit_generated_sorts(
			ctx, module, (0..module.funcs.length().to_int_wrapping()).map(i => i), lines
		)
	}

	if dbg.enabled {
		if has_main {
			(
				dbg
				.func_entries
				.append(
					"  %MsFuncEntry { ptr @ms_entry_thunk, i32 0, i32 0, i32 0, i32 0 }"
				)
			)
			(dbg.func_entries.append(
				"  %MsFuncEntry { ptr @main, i32 0, i32 0, i32 0, i32 0 }"
			))
		}

		emit_debug_tables_and_cu(
			module, dbg, "@.ms_tables_unit", true,
			(0..module.source_files.length().to_int_wrapping()).map(i => i), "", lines
		)
	}

	// The node a header-pointer load names as invariant.
	lines.append(f"!{INVARIANT_NODE} = !\{\}")
	lines.append(f"!{LIKELY_NODE} = !\{!\"branch_weights\", i32 2000, i32 1\}")
	return lines.join("\n")
}

export type LlvmCguOutputs {
	cgu_irs List[String]
	tables_set_ir String
	table_symbols List[String]
}

fn is_llvm_sym_byte(b Int) Bool {
	return (
		(b >= 97 and b <= 122) or (b >= 65 and b <= 90) or (b >= 48 and b <= 57)
		or b == 95 or b == 46
	)
}

// Single-pass index of `@symbol` tokens referenced across emitted LLVM IR lines,
// bucketed by prefix so each CGU avoids repeated whole-IR joins, splits, and scans.
type IrSymIndex {
	all Set[String] = Set[String]()
	arg_syms Set[String] = Set[String]()
	td Set[String] = Set[String]()
	vt Set[String] = Set[String]()
	sh Set[String] = Set[String]()
	jtc Set[String] = Set[String]()
	drop Set[String] = Set[String]()
	fn_syms Set[String] = Set[String]()
	eu Set[String] = Set[String]()
	has_cmp, has_sortcmp, has_native_closure Bool = false
}

fn var IrSymIndex.scan_line(ln &String) Void {
	raw := ln.view_bytes()
	n := raw.length()
	var i = 0

	while i < n.to_int_wrapping() {
		at := raw.index_of_byte(64, i.to_uint64_wrapping())
		if at == null { return }

		start := at + 1
		var end = start
		while end < n and is_llvm_sym_byte(raw.get(end).to_int()) {
			end += 1
		}

		if end > start {
			sym := ln.slice(start, end)
			b0 := raw.get(start).to_int()
			if b0 == 46 and end < n and raw.get(end).to_int() == 44 {
				self.arg_syms.add(sym.clone())
			}

			if not self.all.contains(sym) {
				self.all.add(sym.clone())

				if b0 == 109 {
					if sym.starts_with("ms_fn_") and sym.length() > 6 {
						self.fn_syms.add(sym)
					} else if sym.starts_with("ms_td_") and sym.length() > 6 {
						self.td.add(sym)
					} else if sym.starts_with("ms_drop_") and sym.length() > 8 {
						self.drop.add(sym)
					} else if sym.starts_with("ms_vt_") and sym.length() > 6 {
						self.vt.add(sym)
					} else if sym.starts_with("ms_sh_") and sym.length() > 6 {
						self.sh.add(sym)
					} else if sym.starts_with("ms_jtc_") and sym.length() > 7 {
						self.jtc.add(sym)
					}
				} else if b0 == 46 {
					if sym.starts_with(".enum_unit.") and sym.length() > 11 {
						self.eu.add(sym)
					} else if sym.starts_with(".ms_cmp_") {
						self.has_cmp = true
					} else if sym.starts_with(".sortcmp.") {
						self.has_sortcmp = true
					} else if sym.starts_with(".ms_native_closure_") {
						self.has_native_closure = true
					}
				}
			}
		}

		i = end.to_int_wrapping()
	}
}

fn var IrSymIndex.scan_lines(lines &List[String], from Int) Void {
	for k in from..lines.length().to_int_wrapping() {
		self.scan_line(lines[k])
	}
}

fn sorted_set(s &Set[String]) List[String] {
	var out = s.values()
	out.sort((a, b) => a.compare(b))
	return out
}

fn register_td_candidate(
	module &MirModule, plan &MirCguPlan, ty UInt32, var sym_to_ty &Map[String, UInt32],
	var visited &Set[UInt32]
) Void {
	if visited.contains(ty) { return }

	visited.add(ty)

	sym := cgu_type_desc_sym(module, plan, ty)
	if not cgu_is_runtime_desc_sym(sym) and not sym_to_ty.contains(sym) {
		sym_to_ty[sym] = ty
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		register_td_candidate(
			module, plan, ty - MIR_TY_NULLABLE_BASE, sym_to_ty, visited
		)
		return
	}

	if mir_is_result(ty) {
		register_td_candidate(
			module, plan, mir_result_ok(module, ty), sym_to_ty, visited
		)
		register_td_candidate(
			module, plan, mir_result_err(module, ty), sym_to_ty, visited
		)
		return
	}

	if ty >= MIR_TY_FN_BASE { return }

	if ty >= MIR_TY_PROMISE_BASE {
		idx := (ty - MIR_TY_PROMISE_BASE).to_int()
		if idx < module.promise_inners.length().to_int_wrapping() {
			register_td_candidate(
				module, plan, module.promise_inners[idx], sym_to_ty, visited
			)
		}
		if module.error_struct_ty != 0 {
			register_td_candidate(
				module, plan, module.error_struct_ty, sym_to_ty, visited
			)
		}
		return
	}

	if ty >= MIR_TY_SET_BASE {
		idx := (ty - MIR_TY_SET_BASE).to_int()
		if idx < module.map_keys.length().to_int_wrapping() {
			register_td_candidate(
				module, plan, module.map_keys[idx], sym_to_ty, visited
			)
		}
		if idx < module.map_vals.length().to_int_wrapping() {
			register_td_candidate(
				module, plan, module.map_vals[idx], sym_to_ty, visited
			)
		}
		return
	}

	if ty >= MIR_TY_MAP_BASE {
		idx := (ty - MIR_TY_MAP_BASE).to_int()
		if idx < module.map_keys.length().to_int_wrapping() {
			register_td_candidate(
				module, plan, module.map_keys[idx], sym_to_ty, visited
			)
		}
		if idx < module.map_vals.length().to_int_wrapping() {
			register_td_candidate(
				module, plan, module.map_vals[idx], sym_to_ty, visited
			)
		}
		return
	}

	if ty >= MIR_TY_LIST_BASE {
		idx := (ty - MIR_TY_LIST_BASE).to_int()
		if idx < module.list_elems.length().to_int_wrapping() {
			register_td_candidate(
				module, plan, module.list_elems[idx], sym_to_ty, visited
			)
		}
		return
	}

	if ty >= MIR_TY_ENUM_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		if ei >= 0 and ei < module.enums.length().to_int_wrapping() {
			for ft in module.enums[ei].flat_field_types {
				register_td_candidate(module, plan, ft, sym_to_ty, visited)
			}
		}
		return
	}

	if ty >= MIR_TY_STRUCT_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		if si >= 0 and si < module.structs.length().to_int_wrapping() {
			for ft in module.structs[si].field_types {
				register_td_candidate(module, plan, ft, sym_to_ty, visited)
			}
		}
	}
}

fn emit_cgu_type_defs(
	ctx &EmitCtx, module &MirModule, struct_indices, enum_indices &List[Int],
	var lines &List[String]
) Void {
	var seen_s = Set[String]()

	for si in struct_indices {
		st := module.structs[si]
		if st.is_iface { continue }

		sname := ctx_struct_name(ctx, module, si)
		if seen_s.contains(sname) { continue }

		seen_s.add(sname.clone())

		ftys := (0..st.field_types.length().to_int_wrapping()).map(
			fi => if fi < st.field_is_ptr.length().to_int_wrapping() and st.field_is_ptr[
				fi
			] {
				"ptr"
			} else {
				field_ty(ctx, module, st.field_types[fi])
			}
		)
		lines.append(f"%struct.{sname} = type \{ {ftys.join(", ")} \}")
	}

	var seen_e = Set[String]()

	for ei in enum_indices {
		en := module.enums[ei]
		ename := ctx_enum_name(ctx, module, ei)
		if seen_e.contains(ename) { continue }

		seen_e.add(ename.clone())

		var parts = ["i64"]
		for ft in en.flat_field_types {
			parts.append(llvm_ty_ctx(ctx, module, ft))
		}
		lines.append(f"%enum.{ename} = type \{ {parts.join(", ")} \}")
	}
}

fn emit_worker_cgu_ir(
	ctx &EmitCtx, module &MirModule, cgu &MirCgu, sym_to_fidx &Map[String, Int],
	prelude_table &List[PreludeEntry], base_declared &Map[String, Bool], dbg_on Bool
) String {
	var dbg = DebugMeta(
		enabled: dbg_on, next_id: (5 + cgu.local_files.length()).to_uint32() or 5,
		nodes: [], loc_cache: Map[String, UInt32](), str_offsets: Map[String, UInt32](),
		str_bytes: [], str_len: 0, func_entries: [], line_entries: [], line_scopes: [],
		scope_entries: [], site_seq: 0, use_file_map: true,
		file_map: cgu.file_map.clone()
	)
	var owned_syms = Set[String]()
	var body_lines = List[String]()

	for local_i in 0..cgu.func_indices.length().to_int_wrapping() {
		f_idx := cgu.func_indices[local_i]
		owned_syms.add(ctx.plan.fn_symbols[f_idx].clone())
		emit_func_with_dbg(
			ctx, module, module.funcs[f_idx], f_idx, local_i, dbg, body_lines
		)
	}

	var syms = IrSymIndex()
	syms.scan_lines(body_lines, 0)

	var helper_lines = List[String]()

	if module.uses_runtime {
		emit_scalar_cmps(syms, helper_lines)
		emit_sort_thunks(ctx, module, syms, helper_lines)
		emit_generated_sorts(ctx, module, cgu.func_indices, helper_lines)
		helper_lines.append_all(probe_definitions_for(module, cgu.func_indices))
	}

	if not helper_lines.is_empty() {
		syms.scan_lines(helper_lines, 0)
	}

	td_syms := sorted_set(syms.td)
	vt_syms := sorted_set(syms.vt)
	sh_syms := sorted_set(syms.sh)
	jtc_syms := sorted_set(syms.jtc)
	drop_syms := sorted_set(syms.drop)
	fn_syms := sorted_set(syms.fn_syms)
	eu_syms := sorted_set(syms.eu)
	var native_closure_lines = List[String]()
	if module.uses_runtime {
		emit_native_closure_helpers(syms, false, native_closure_lines)
	}
	if not native_closure_lines.is_empty() {
		syms.scan_lines(native_closure_lines, 0)
	}

	var lines = List[String]()
	emit_llvm_prelude_decls_from_syms(prelude_table, syms, lines)

	worker_libc_alloc := (
		not module.uses_runtime
		and (syms.all.contains(alloc_fn(module)) or syms.all.contains(free_fn(module)))
	)

	if worker_libc_alloc {
		lines.append("declare ptr @malloc(i64)")  // allocator: the libc fallback of a program without the runtime
		lines.append("declare void @free(ptr)")  // allocator: the libc fallback of a program without the runtime
	}

	emit_cgu_type_defs(ctx, module, cgu.used_structs, cgu.used_enums, lines)

	for eu in eu_syms {
		dot := (eu.last_index_of(".") or 18446744073709551615).to_int_wrapping()

		if dot >= 0 {
			ci_s := eu.slice((dot + 1).to_uint64_wrapping(), eu.length())
			lines.append(
				f"@{eu} = private unnamed_addr constant \{ i64 \} \{ i64 {ci_s} \}"
			)
		}
	}

	if module.uses_runtime {
		if syms.all.contains(".ms_nl") {
			lines.append(
				"@.ms_nl_bytes = private unnamed_addr constant [1 x i8] c\"\\0A\""
			)
			lines.append(
				f"@.ms_nl = private unnamed_addr constant %MsString \{ ptr @.ms_nl_bytes, i64 {STATIC_STR_TAG + 1} \}"
			)
		}

		for local_i in 0..cgu.func_indices.length().to_int_wrapping() {
			f := module.funcs[cgu.func_indices[local_i]]

			for s_idx in 0..f.strings.length().to_int_wrapping() {
				s := f.strings[s_idx]
				n := s.view_bytes().length()
				if n <= 15 { continue }

				esc := llvm_escape_bytes(s)
				lines.append(
					f"@.str.{local_i}.{s_idx} = private unnamed_addr constant [{n} x i8] c\"{esc}\""
				)
			}

			for k in 0..f.list_consts.length().to_int_wrapping() {
				items := f.list_consts[k].map(v => f"i64 {v}").join(", ")
				lines.append(
					f"@.lc.{local_i}.{k} = private unnamed_addr constant [{f.list_consts[k].length()} x i64] [{items}]"
				)
			}
		}
	}

	for td in td_syms {
		lines.append(f"@{td} = external constant %MsTypeDesc")
	}
	for vt in vt_syms {
		lines.append(f"@{vt} = external constant i8")
	}
	for sh in sh_syms {
		lines.append(f"@{sh} = external constant i8")
	}
	for jtc in jtc_syms {
		lines.append(f"declare i64 @{jtc}(i64, ptr, ptr)")
	}
	if syms.all.contains("msstd_json_parse_tree") {
		lines.append(
			"declare i8 @msstd_json_parse_tree(ptr, i8, i64, i8, i64, i8, i64, ptr, ptr, ptr, ptr)"
		)
	}
	for ds in drop_syms {
		lines.append(f"declare void @{ds}(ptr)")
	}

	var declared = Map[String, Bool]()

	if worker_libc_alloc {
		declared["malloc"] = true
		declared["free"] = true
	}

	for cid in cgu.ref_funcs {
		cf := module.funcs[cid]
		if cf.is_extern {
			emit_extern_func_decl(ctx, module, cf, base_declared, declared, lines)
		}
	}

	for sym in fn_syms {
		if owned_syms.contains(sym) { continue }

		f_idx := sym_to_fidx.get(sym)
		if f_idx != null {
			emit_mir_func_decl(ctx, module, f_idx, lines)
		}
	}

	lines.append_all(native_closure_lines)
	lines.append("")
	lines.append_all(body_lines)
	lines.append_all(helper_lines)
	if dbg_on {
		emit_debug_tables_and_cu(
			module, dbg, f"@{cgu.table_symbol}", false, cgu.local_files, cgu.name, lines
		)
	}
	lines.append(f"!{INVARIANT_NODE} = !\{\}")
	lines.append(f"!{LIKELY_NODE} = !\{!\"branch_weights\", i32 2000, i32 1\}")
	return lines.join("\n")
}

type WorkerTdItem {
	sym String
	ty UInt32
}

fn add_worker_td(
	module &MirModule, plan &MirCguPlan, ty UInt32, var seen &Set[String],
	var out &List[WorkerTdItem]
) Void {
	sym := cgu_type_desc_sym(module, plan, ty)
	if cgu_is_runtime_desc_sym(sym) or seen.contains(sym) { return }

	seen.add(sym.clone())
	out.append(WorkerTdItem(sym: sym, ty: ty))
}

// Collects every non-runtime `@ms_td_*` type that worker CGU instructions can directly
// reference (`MOP_VALUE_COPY`, `MOP_BOX_COPY_DEEP`, `MOP_ENV_CLONE`, and described
// extern `MOP_CALL`s), sorted canonically by descriptor symbol. Shared by
// `emit_common_cgu_ir` and `llvm_common_key_indexed` so `__ms_common` stays decoupled
// from worker emission with zero key/emitter drift.
export fn collect_worker_td_types(module &MirModule, plan &MirCguPlan) List[UInt32] {
	if not module.uses_runtime { return [] }

	var seen = Set[String]()
	var items = List[WorkerTdItem]()

	for f in module.funcs {
		if f.is_extern or f.blocks.is_empty() { continue }

		for i in 0..f.ops.length().to_int_wrapping() {
			op := f.ops[i]

			if op == MOP_VALUE_COPY {
				if type_needs_drop(module, f.tys[i]) {
					add_worker_td(module, plan, f.tys[i], seen, items)
				}
			} else if op == MOP_BOX_COPY_DEEP or op == MOP_ENV_CLONE {
				if type_needs_drop(module, f.b[i]) {
					add_worker_td(module, plan, f.b[i], seen, items)
				}
			} else if op == MOP_CALL {
				callee := module.funcs[f.a[i].to_int()]
				if not callee.is_extern or c_sig_needed(module, callee) { continue }

				ty := f.tys[i]
				tree := (
					mir_is_result(ty)
					and native_symbol(callee.name) == "msstd_json_decode"
					and is_json_tree(module, mir_result_ok(module, ty))
				)
				kinds := described_kinds(
					module,
					if tree { "msstd_json_parse_tree" } else { callee.name.clone() }
				)
				if kinds.is_empty() { continue }

				ex := f.b[i].to_int()
				var argc = f.extra[ex].to_int()
				if tree { argc -= 1 }

				limit := described_count(kinds, ty)
				var ki = 0
				var ai = 0
				var has_addressed = false
				var addressed = MIR_TY_VOID
				var coll_ty = MIR_TY_VOID

				while ai < argc {
					arg_id := f.extra[ex + 1 + ai]
					pty := if ai < callee.local_types.length().to_int_wrapping() {
						callee.local_types[ai]
					} else {
						f.tys[arg_id.to_int()]
					}

					while (
						ki < limit
						and (
							kinds[ki] == NS_VALUE_DESC or kinds[ki] == NS_SHAPE
							or is_collection_desc(kinds[ki])
						)
					) {
						if is_collection_desc(kinds[ki]) {
							add_worker_td(
								module, plan,
								collection_desc_type(module, kinds[ki], coll_ty), seen,
								items
							)
						} else if kinds[ki] == NS_VALUE_DESC {
							add_worker_td(
								module, plan,
								described_type(module, has_addressed, addressed, ty),
								seen, items
							)
						}

						ki += 1
					}

					if coll_ty == MIR_TY_VOID and is_collection_ty(pty) {
						coll_ty = pty
					}

					raw_record := is_raw_record(kinds, ki, limit, pty)
					is_var := (
						ai < callee.param_is_var.length().to_int_wrapping()
						and callee.param_is_var[ai]
					)
					span := kind_span(module, kinds, ki, limit, pty)
					by_address := (
						ki < limit
						and (kinds[ki] == NS_ADDR_MUT or kinds[ki] == NS_ADDR_IN)
					)
					ki += span

					if (
						not raw_record
						and not (
							pty >= MIR_TY_FN_BASE and pty < MIR_TY_RESULT_BASE
							and not is_var
						)
						and by_address
					) {
						has_addressed = true
						addressed = pty
					}

					ai += 1
				}

				while (
					ki < limit
					and (
						kinds[ki] == NS_VALUE_DESC or kinds[ki] == NS_SHAPE
						or kinds[ki] == NS_TREE_CTOR or is_collection_desc(kinds[ki])
					)
				) {
					if is_collection_desc(kinds[ki]) {
						add_worker_td(
							module, plan,
							collection_desc_type(module, kinds[ki], coll_ty), seen,
							items
						)
					} else if kinds[ki] == NS_VALUE_DESC {
						add_worker_td(
							module, plan,
							described_type(module, has_addressed, addressed, ty), seen,
							items
						)
					}

					ki += 1
				}
			}
		}
	}

	items.sort((a, b) => a.sym.compare(b.sym))
	return items.map(it => it.ty)
}

fn emit_common_cgu_ir(
	ctx &EmitCtx, module &MirModule, plan &MirCguPlan, common_cgu &MirCgu,
	sym_to_fidx &Map[String, Int], prelude_table &List[PreludeEntry], dbg_on Bool
) String {
	var dbg = DebugMeta(
		enabled: dbg_on, next_id: 5, nodes: [], loc_cache: Map[String, UInt32](),
		str_offsets: Map[String, UInt32](), str_bytes: [], str_len: 0, func_entries: [],
		line_entries: [], line_scopes: [], scope_entries: [], site_seq: 0,
		use_file_map: true, file_map: Map[Int, Int]()
	)
	var common_body = List[String]()
	var defined_tds = Set[String]()
	var opt_descs = Map[UInt32, Layout]()

	if module.uses_runtime {
		common_body.append(
			"@ms_td_i8 = unnamed_addr constant %MsTypeDesc { i32 1, i32 1, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr null, ptr null }"
		)
		common_body.append(
			"@ms_td_i16 = unnamed_addr constant %MsTypeDesc { i32 2, i32 2, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr null, ptr null }"
		)
		common_body.append(
			"@ms_td_i32 = unnamed_addr constant %MsTypeDesc { i32 4, i32 4, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr null, ptr null }"
		)
		defined_tds.add("ms_td_i8")
		defined_tds.add("ms_td_i16")
		defined_tds.add("ms_td_i32")

		s_syms := (0..module.structs.length().to_int_wrapping()).map(
			i => cgu_type_desc_sym(
				module, plan, MIR_TY_STRUCT_BASE + (i.to_uint32() or 0)
			)
		)
		var s_order = (0..module.structs.length().to_int_wrapping()).map(i => i)

		s_order.sort(
			(a, b) => {
				cmp := s_syms[a].compare(s_syms[b])
				if cmp != 0 { return cmp } return (a - b)
			}
		)

		var shape_eq_hash = List[UInt32]()

		for si in s_order {
			st := module.structs[si]
			sty := MIR_TY_STRUCT_BASE + (si.to_uint32() or 0)
			td_raw := s_syms[si]
			if defined_tds.contains(td_raw) { continue }

			defined_tds.add(td_raw.clone())

			needs_shape_eh := (
				not st.is_iface and not st.is_foreign
				and (st.is_word or struct_needs_drop(module, si))
				and (st.eq_hook_fn == 0 or st.hash_hook_fn == 0)
			)
			if needs_shape_eh {
				shape_eq_hash.append(sty)
			}

			eq_sym := if st.eq_hook_fn != 0 {
				ctx_fn_sym(ctx, module, st.eq_hook_fn.to_int() - 1)
			} else if needs_shape_eh {
				f"@.eq_ty.{sty}"
			} else {
				"null"
			}
			hash_sym := if st.hash_hook_fn != 0 {
				ctx_fn_sym(ctx, module, st.hash_hook_fn.to_int() - 1)
			} else if needs_shape_eh {
				f"@.hash_ty.{sty}"
			} else {
				"null"
			}

			if st.is_iface {
				idrop := f"__iface_drop_{si}"
				icopy := f"__iface_copy_{si}"

				if (
					plan.fn_name_to_idx.contains(idrop)
					and plan.fn_name_to_idx.contains(icopy)
				) {
					common_body.append(
						f"@{td_raw} = unnamed_addr constant %MsTypeDesc \{ i32 16, i32 8, i32 10, i32 0, ptr null, ptr null, ptr {ctx_fn_sym_by_name(ctx, idrop)}, ptr {ctx_fn_sym_by_name(ctx, icopy)}, ptr null, ptr null \}"
					)
				} else {
					common_body.append(
						f"@{td_raw} = unnamed_addr constant %MsTypeDesc \{ i32 16, i32 8, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr null, ptr null \}"
					)
				}
			} else if st.is_foreign {
				common_body.append(
					f"@{td_raw} = unnamed_addr constant %MsTypeDesc \{ i32 8, i32 8, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr {eq_sym}, ptr {hash_sym} \}"
				)
			} else if st.is_word {
				common_body.append(
					f"@{td_raw} = unnamed_addr constant %MsTypeDesc \{ i32 8, i32 8, i32 5, i32 0, ptr null, ptr null, ptr null, ptr null, ptr {eq_sym}, ptr {hash_sym} \}"
				)
			} else if struct_needs_drop(module, si) {
				sname := ctx_struct_name(ctx, module, si)
				common_body.append(
					f"@{td_raw} = unnamed_addr constant %MsTypeDesc \{ i32 ptrtoint (ptr getelementptr (%struct.{sname}, ptr null, i32 1) to i32), i32 8, i32 10, i32 0, ptr null, ptr null, ptr {ctx_drop_struct_sym(ctx, si)}, ptr @.copy_struct.{sname}, ptr {eq_sym}, ptr {hash_sym} \}"
				)
			} else {
				sname := ctx_struct_name(ctx, module, si)
				common_body.append(
					f"@{td_raw} = unnamed_addr constant %MsTypeDesc \{ i32 ptrtoint (ptr getelementptr (%struct.{sname}, ptr null, i32 1) to i32), i32 8, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr {eq_sym}, ptr {hash_sym} \}"
				)
			}
		}

		e_syms := (0..module.enums.length().to_int_wrapping()).map(
			i => cgu_type_desc_sym(
				module, plan, MIR_TY_ENUM_BASE + (i.to_uint32() or 0)
			)
		)
		var e_order = (0..module.enums.length().to_int_wrapping()).map(i => i)

		e_order.sort(
			(a, b) => {
				cmp := e_syms[a].compare(e_syms[b])
				if cmp != 0 { return cmp } return (a - b)
			}
		)

		for ei in e_order {
			en := module.enums[ei]
			ety := MIR_TY_ENUM_BASE + (ei.to_uint32() or 0)
			td_raw := e_syms[ei]
			if defined_tds.contains(td_raw) { continue }

			defined_tds.add(td_raw.clone())

			ename := ctx_enum_name(ctx, module, ei)
			esize := if en.boxed {
				"8"
			} else {
				f"ptrtoint (ptr getelementptr (%enum.{ename}, ptr null, i32 1) to i32)"
			}
			needs_drop := enum_needs_drop(module, ei)
			needs_shape_eh := (
				needs_drop and (en.eq_hook_fn == 0 or en.hash_hook_fn == 0)
			)
			if needs_shape_eh {
				shape_eq_hash.append(ety)
			}

			eq_sym := if en.eq_hook_fn != 0 {
				ctx_fn_sym(ctx, module, en.eq_hook_fn.to_int() - 1)
			} else if needs_shape_eh {
				f"@.eq_ty.{ety}"
			} else {
				"null"
			}
			hash_sym := if en.hash_hook_fn != 0 {
				ctx_fn_sym(ctx, module, en.hash_hook_fn.to_int() - 1)
			} else if needs_shape_eh {
				f"@.hash_ty.{ety}"
			} else {
				"null"
			}

			if needs_drop {
				common_body.append(
					f"@{td_raw} = unnamed_addr constant %MsTypeDesc \{ i32 {esize}, i32 8, i32 10, i32 0, ptr null, ptr null, ptr {ctx_drop_enum_sym(ctx, ei)}, ptr @.copy_enum.{ename}, ptr {eq_sym}, ptr {hash_sym} \}"
				)
			} else {
				common_body.append(
					f"@{td_raw} = unnamed_addr constant %MsTypeDesc \{ i32 {esize}, i32 8, i32 6, i32 0, ptr null, ptr null, ptr null, ptr null, ptr {eq_sym}, ptr {hash_sym} \}"
				)
			}
		}

		emit_drop_glue_funcs(ctx, module, common_body)

		l_syms := (0..module.list_elems.length().to_int_wrapping()).map(
			i => cgu_type_desc_sym(
				module, plan, MIR_TY_LIST_BASE + (i.to_uint32() or 0)
			)
		)
		var l_order = (0..module.list_elems.length().to_int_wrapping()).map(i => i)

		l_order.sort(
			(a, b) => {
				cmp := l_syms[a].compare(l_syms[b])
				if cmp != 0 { return cmp } return (a - b)
			}
		)

		for li in l_order {
			td_raw := l_syms[li]
			if defined_tds.contains(td_raw) { continue }

			defined_tds.add(td_raw.clone())

			ed := ctx_type_desc_sym(ctx, module, module.list_elems[li])
			common_body.append(
				f"@{td_raw} = unnamed_addr constant %MsTypeDesc \{ i32 24, i32 8, i32 7, i32 0, ptr {ed}, ptr null, ptr null, ptr null, ptr null, ptr null \}"
			)
		}

		m_syms := (0..module.map_keys.length().to_int_wrapping()).map(
			i => cgu_type_desc_sym(
				module, plan, MIR_TY_MAP_BASE + (i.to_uint32() or 0)
			)
		)
		var m_order = (0..module.map_keys.length().to_int_wrapping()).map(i => i)

		m_order.sort(
			(a, b) => {
				cmp := m_syms[a].compare(m_syms[b])
				if cmp != 0 { return cmp } return (a - b)
			}
		)

		for mi in m_order {
			td_raw := m_syms[mi]
			if defined_tds.contains(td_raw) { continue }

			defined_tds.add(td_raw.clone())

			kd := ctx_type_desc_sym(ctx, module, module.map_keys[mi])
			vd := ctx_type_desc_sym(ctx, module, module.map_vals[mi])
			common_body.append(
				f"@{td_raw} = unnamed_addr constant %MsTypeDesc \{ i32 56, i32 8, i32 8, i32 0, ptr {kd}, ptr {vd}, ptr null, ptr null, ptr null, ptr null \}"
			)
		}

		var shape_types = List[UInt32]()
		var seen_shapes = Set[String]()

		for sf in module.funcs {
			if sf.blocks.is_empty() { continue }

			for si in 0..sf.ops.length().to_int_wrapping() {
				if sf.ops[si] != MOP_CALL { continue }

				callee := module.funcs[sf.a[si].to_int()]
				if not callee.is_extern { continue }
				if not takes_shape(described_kinds(module, callee.name)) { continue }

				st := shape_type_of(module, callee, sf.tys[si])
				ssym := ctx_shape_sym(ctx, module, st)

				if not seen_shapes.contains(ssym) {
					seen_shapes.add(ssym)
					shape_types.append(st)
				}
			}
		}

		for ty in shape_eq_hash {
			ssym := ctx_shape_sym(ctx, module, ty)

			if not seen_shapes.contains(ssym) {
				seen_shapes.add(ssym)
				shape_types.append(ty)
			}
		}

		shape_types.sort(
			(a, b) => {
				sa := ctx_shape_sym(ctx, module, a)
				sb := ctx_shape_sym(ctx, module, b)
				cmp := sa.compare(sb)
				if cmp != 0 { return cmp } return a.to_int() - b.to_int()
			}
		)

		var ctors = Map[UInt32, Bool]()
		var wrappers = Set[String]()
		for st in shape_types {
			shape_table_ir_ctx(ctx, module, st, opt_descs, ctors, wrappers, common_body)
		}

		if not shape_eq_hash.is_empty() {
			common_body.append("declare i8 @msstd_value_equals(ptr, ptr, ptr)")
			common_body.append("declare i64 @msstd_value_hash(ptr, ptr)")

			for ty in shape_eq_hash {
				sh := ctx_shape_sym(ctx, module, ty)
				common_body.append(f"define private i8 @.eq_ty.{ty}(ptr %a, ptr %b) \{")
				common_body.append(
					f"  %r = call i8 @msstd_value_equals(ptr {sh}, ptr %a, ptr %b)"
				)
				common_body.append("  ret i8 %r")
				common_body.append("}")
				common_body.append(f"define private i64 @.hash_ty.{ty}(ptr %a) \{")
				common_body.append(
					f"  %r = call i64 @msstd_value_hash(ptr {sh}, ptr %a)"
				)
				common_body.append("  ret i64 %r")
				common_body.append("}")
			}
		}

		var seen_jtc = Set[String]()
		for ct in ctors.keys() {
			seen_jtc.add(ctx_tree_ctor_sym(ctx, module, ct))
		}

		for sf in module.funcs {
			for si in 0..sf.ops.length().to_int_wrapping() {
				if sf.ops[si] != MOP_CALL { continue }

				callee := module.funcs[sf.a[si].to_int()]
				if not callee.is_extern { continue }

				kinds := described_kinds(module, callee.name)
				is_tree := (
					mir_is_result(sf.tys[si])
					and native_symbol(callee.name) == "msstd_json_decode"
					and is_json_tree(module, mir_result_ok(module, sf.tys[si]))
				)
				if not is_tree and not kinds.contains(NS_TREE_CTOR) { continue }

				t := mir_result_ok(module, sf.tys[si])
				jsym := ctx_tree_ctor_sym(ctx, module, t)
				if seen_jtc.contains(jsym) { continue }

				seen_jtc.add(jsym)
				ctors[t] = true
				tree_ctor_ir(module, t, ctx, common_body)
			}
		}

		if not ctors.is_empty() {
			common_body.append(
				"declare i8 @msstd_json_parse_tree(ptr, i8, i64, i8, i64, i8, i64, ptr, ptr, ptr, ptr)"
			)
		}
	}

	emit_iface_vtables(ctx, module, common_body)

	if module.uses_runtime {
		// Index every candidate type from deterministic module type tables, function
		// signatures, sorted shape optionals, and `worker_td_tys` so worklist-driven
		// `@ms_td_*` definitions never depend on unhashed function-body locals or map
		// iteration order.
		var sym_to_ty = Map[String, UInt32]()
		var visited = Set[UInt32]()
		register_td_candidate(module, plan, MIR_TY_VOID, sym_to_ty, visited)
		if module.error_struct_ty != 0 {
			register_td_candidate(
				module, plan, module.error_struct_ty, sym_to_ty, visited
			)
		}
		if module.native_failure_ty != 0 {
			register_td_candidate(
				module, plan, module.native_failure_ty, sym_to_ty, visited
			)
		}
		for si in 0..module.structs.length().to_int_wrapping() {
			register_td_candidate(
				module, plan, MIR_TY_STRUCT_BASE + (si.to_uint32() or 0), sym_to_ty,
				visited
			)
		}
		for ei in 0..module.enums.length().to_int_wrapping() {
			register_td_candidate(
				module, plan, MIR_TY_ENUM_BASE + (ei.to_uint32() or 0), sym_to_ty,
				visited
			)
		}
		for li in 0..module.list_elems.length().to_int_wrapping() {
			register_td_candidate(
				module, plan, MIR_TY_LIST_BASE + (li.to_uint32() or 0), sym_to_ty,
				visited
			)
		}

		for mi in 0..module.map_keys.length().to_int_wrapping() {
			register_td_candidate(
				module, plan, MIR_TY_MAP_BASE + (mi.to_uint32() or 0), sym_to_ty,
				visited
			)
			register_td_candidate(
				module, plan, MIR_TY_SET_BASE + (mi.to_uint32() or 0), sym_to_ty,
				visited
			)
		}

		for pi in 0..module.promise_inners.length().to_int_wrapping() {
			register_td_candidate(
				module, plan, MIR_TY_PROMISE_BASE + (pi.to_uint32() or 0), sym_to_ty,
				visited
			)
		}
		for ri in 0..module.result_oks.length().to_int_wrapping() {
			register_td_candidate(
				module, plan, MIR_TY_RESULT_BASE + (ri.to_uint32() or 0), sym_to_ty,
				visited
			)
		}
		for fi in 0..module.fn_param_counts.length().to_int_wrapping() {
			register_td_candidate(
				module, plan, MIR_TY_FN_BASE + (fi.to_uint32() or 0), sym_to_ty, visited
			)
		}

		for bt in module.boxed_opts {
			register_td_candidate(module, plan, bt, sym_to_ty, visited)
			register_td_candidate(
				module, plan, MIR_TY_NULLABLE_BASE + bt, sym_to_ty, visited
			)
		}

		for f in module.funcs {
			if f.ret_type >= MIR_TY_STRUCT_BASE {
				register_td_candidate(module, plan, f.ret_type, sym_to_ty, visited)
			}
			for p in 0..f.param_count.to_int() {
				if (
					p < f.local_types.length().to_int_wrapping()
					and f.local_types[p] >= MIR_TY_STRUCT_BASE
				) {
					register_td_candidate(
						module, plan, f.local_types[p], sym_to_ty, visited
					)
				}
			}
		}

		var opt_keys = opt_descs.keys().clone()
		opt_keys.sort((a, b) => a.to_int() - b.to_int())
		for ot in opt_keys {
			register_td_candidate(module, plan, ot, sym_to_ty, visited)
		}

		worker_td_tys := collect_worker_td_types(module, plan)
		for wt in worker_td_tys {
			register_td_candidate(module, plan, wt, sym_to_ty, visited)
		}

		var pending = List[String]()
		var queued = Set[String]()

		for wt in worker_td_tys {
			s := cgu_type_desc_sym(module, plan, wt)

			if not defined_tds.contains(s) and not queued.contains(s) {
				queued.add(s.clone())
				pending.append(s)
			}
		}

		var common_td_syms = IrSymIndex()
		common_td_syms.scan_lines(common_body, 0)

		for s in sorted_set(common_td_syms.td) {
			if not defined_tds.contains(s) and not queued.contains(s) {
				queued.add(s.clone())
				pending.append(s.clone())
			}
		}

		pending.sort((a, b) => a.compare(b))

		var need_slot_eq_hash = false
		var pi = 0

		while pi < pending.length().to_int_wrapping() {
			sym := pending[pi]
			pi += 1
			if defined_tds.contains(sym) { continue }

			defined_tds.add(sym.clone())

			ty := sym_to_ty.get(sym)
			if ty == null { continue }

			before := common_body.length()
			if emit_type_desc_named(ctx, module, ty, f"@{sym}", true, common_body) {
				need_slot_eq_hash = true
			}

			var fresh_syms = IrSymIndex()
			fresh_syms.scan_lines(common_body, before.to_int_wrapping())

			for ns in sorted_set(fresh_syms.td) {
				if not defined_tds.contains(ns) and not queued.contains(ns) {
					queued.add(ns.clone())
					pending.append(ns)
				}
			}
		}

		if need_slot_eq_hash {
			common_body.append("declare i1 @ms_slot_equal(ptr, ptr, ptr)")
			common_body.append("declare i64 @ms_slot_hash(ptr, ptr)")
		}
	}

	if plan.main_idx >= 0 {
		main_ret := module.funcs[plan.main_idx].ret_type
		if module.uses_runtime and dbg_on {
			common_body.append("@ms_tables = external constant i8")
		}

		if module.uses_runtime and mir_is_result(main_ret) {
			common_body.append(
				"@.ms_err_prefix = private unnamed_addr constant [7 x i8] c\"error: \""
			)
			common_body.append(
				"@.ms_err_nl = private unnamed_addr constant [1 x i8] c\"\\0A\""
			)
		}

		emit_entry_point(ctx, module, main_ret, dbg_on, common_body)

		if dbg_on {
			(
				dbg
				.func_entries
				.append(
					"  %MsFuncEntry { ptr @ms_entry_thunk, i32 0, i32 0, i32 0, i32 0 }"
				)
			)
			(dbg.func_entries.append(
				"  %MsFuncEntry { ptr @main, i32 0, i32 0, i32 0, i32 0 }"
			))
		}
	}

	var common_syms = IrSymIndex()
	common_syms.scan_lines(common_body, 0)

	var lines = List[String]()
	emit_llvm_prelude_decls_from_syms(prelude_table, common_syms, lines)

	common_libc_alloc := (
		not module.uses_runtime
		and (
			common_syms.all.contains(alloc_fn(module))
			or common_syms.all.contains(free_fn(module))
		)
	)

	if common_libc_alloc {
		lines.append("declare ptr @malloc(i64)")  // allocator: the libc fallback of a program without the runtime
		lines.append("declare void @free(ptr)")  // allocator: the libc fallback of a program without the runtime
	}

	var all_s = (0..module.structs.length().to_int_wrapping()).map(i => i)

	all_s.sort(
		(a, b) => {
			cmp := plan.struct_ir_names[a].compare(plan.struct_ir_names[b])
			if cmp != 0 { return cmp } return (a - b)
		}
	)

	var all_e = (0..module.enums.length().to_int_wrapping()).map(i => i)

	all_e.sort(
		(a, b) => {
			cmp := plan.enum_ir_names[a].compare(plan.enum_ir_names[b])
			if cmp != 0 { return cmp } return (a - b)
		}
	)

	emit_cgu_type_defs(ctx, module, all_s, all_e, lines)

	for sym in sorted_set(common_syms.fn_syms) {
		f_idx := sym_to_fidx.get(sym)
		if f_idx != null {
			emit_mir_func_decl(ctx, module, f_idx, lines)
		}
	}

	lines.append("")
	lines.append_all(common_body)
	if dbg_on {
		emit_debug_tables_and_cu(
			module, dbg, f"@{common_cgu.table_symbol}", false, [], "__ms_common", lines
		)
	}
	lines.append(f"!{INVARIANT_NODE} = !\{\}")
	lines.append(f"!{LIKELY_NODE} = !\{!\"branch_weights\", i32 2000, i32 1\}")
	return lines.join("\n")
}

// Read-only shared tables prepared once per multi-CGU Release build so worker CGUs can
// be emitted on demand and in parallel without duplicating `MirCguPlan` lookups.
export type LlvmCguShared {
	ctx EmitCtx
	dbg_on Bool
	prelude_table List[PreludeEntry]
	base_declared Map[String, Bool]
	sym_to_fidx Map[String, Int]
}

fn collect_boxed_ifaces(module &MirModule) Set[Int] {
	var boxed = Set[Int]()

	for mf in module.funcs {
		if mf.is_extern or mf.blocks.is_empty() { continue }

		for mi in 0..mf.ops.length().to_int_wrapping() {
			if mf.ops[mi] == MOP_IFACE_BOX {
				cty := mf.tys[mf.a[mi].to_int()]
				isid := mf.b[mi]
				boxed.add(cty.to_int() * 4294967296 + isid.to_int())
			}
		}
	}

	return boxed
}

export fn prepare_llvm_cgu_shared(module &MirModule, plan &MirCguPlan) LlvmCguShared {
	ctx := emit_ctx_multi_indexed(plan, collect_boxed_ifaces(module))
	dbg_on := module.uses_runtime and not module.source_files.is_empty()
	prelude_table := build_prelude_table(module.uses_runtime)
	base_declared := runtime_declared_set()
	var sym_to_fidx = Map[String, Int]()

	for i in 0..plan.fn_symbols.length().to_int_wrapping() {
		sym := plan.fn_symbols[i]
		if not sym.is_empty() and not sym_to_fidx.contains(sym) {
			sym_to_fidx[sym.clone()] = i
		}
	}

	return LlvmCguShared(
		ctx: ctx, dbg_on: dbg_on, prelude_table: prelude_table,
		base_declared: base_declared, sym_to_fidx: sym_to_fidx
	)
}

export fn emit_llvm_worker_cgu_ir(
	shared &LlvmCguShared, module &MirModule, cgu &MirCgu
) String => emit_worker_cgu_ir(
	shared.ctx, module, cgu, shared.sym_to_fidx, shared.prelude_table,
	shared.base_declared, shared.dbg_on
)

export fn emit_llvm_common_cgu_ir(
	shared &LlvmCguShared, module &MirModule, plan &MirCguPlan
) String => emit_common_cgu_ir(
	shared.ctx, module, plan, plan.cgus[0], shared.sym_to_fidx, shared.prelude_table,
	shared.dbg_on
)

export fn emit_llvm_tables_set_ir(table_syms &List[String]) String {
	if table_syms.is_empty() { return "" }

	var ts_lines = List[String]()
	var ptrs = List[String]()

	for sym in table_syms {
		ts_lines.append(f"@{sym} = external constant i8")
		ptrs.append(f"ptr @{sym}")
	}

	n := table_syms.length()
	ts_lines.append(
		f"@ms_tables = constant \{ i32, i32, [{n} x ptr] \} \{ i32 4, i32 {n}, [{n} x ptr] [ {ptrs.join(", ")} ] \}"
	)
	return ts_lines.join("\n")
}

// Emits LLVM IR for every CGU in `plan` plus the ABI 4 `@ms_tables` aggregator unit.
export fn emit_llvm_cgus(module &MirModule, plan &MirCguPlan) LlvmCguOutputs {
	if not plan.multi or plan.cgus.length() <= 1 {
		return LlvmCguOutputs(
			cgu_irs: [emit_llvm_ir(module)], tables_set_ir: "", table_symbols: []
		)
	}

	shared := prepare_llvm_cgu_shared(module, plan)
	var cgu_irs = [emit_llvm_common_cgu_ir(shared, module, plan)]
	for ci in 1..plan.cgus.length().to_int_wrapping() {
		cgu_irs.append(emit_llvm_worker_cgu_ir(shared, module, plan.cgus[ci]))
	}
	if not shared.dbg_on {
		return LlvmCguOutputs(cgu_irs: cgu_irs, tables_set_ir: "", table_symbols: [])
	}

	table_syms := plan.cgus.map(cgu => cgu.table_symbol.clone())
	return LlvmCguOutputs(
		cgu_irs: cgu_irs, tables_set_ir: emit_llvm_tables_set_ir(table_syms),
		table_symbols: table_syms
	)
}

fn inline_str_const(s &String) String {
	raw := s.view_bytes()
	var low = 0
	var high = 0
	var scale = 1

	for bi in 0..raw.length().to_int_wrapping() {
		byte := raw.get(bi.to_uint64_wrapping()).to_int()
		weight := if bi == 7 and byte >= 128 { byte - 256 } else { byte }

		if bi < 8 {
			low += weight * scale
		} else {
			high += byte * scale
		}

		scale = if bi == 7 { 1 } else { scale * 256 }
	}

	tag := (
		(4611686018427387904 + raw.length() * 72057594037927936).to_int_wrapping()
		+ high
	)
	return f"\{ ptr inttoptr (i64 {low} to ptr), i64 {tag} \}"
}

fn scalar_cmp_sym(et UInt32) String {
	if et == MIR_TY_STRING { return "@.ms_cmp_str" }
	if et == MIR_TY_INT8 { return "@.ms_cmp_i8" }
	if et == MIR_TY_INT16 { return "@.ms_cmp_i16" }
	if et == MIR_TY_INT32 { return "@.ms_cmp_i32" }
	if et == MIR_TY_UINT8 { return "@.ms_cmp_u8" }
	if et == MIR_TY_UINT16 { return "@.ms_cmp_u16" }
	if et == MIR_TY_UINT32 { return "@.ms_cmp_u32" }
	if et == MIR_TY_UINT64 { return "@.ms_cmp_u64" }
	if et == MIR_TY_FLOAT32 { return "@.ms_cmp_f32" }
	if et == MIR_TY_FLOAT64 { return "@.ms_cmp_f64" }

	return ""
}

fn emit_int_cmp(
	syms &IrSymIndex, var lines &List[String], bare_sym, ty, lt_op, gt_op &String
) Void {
	if not syms.arg_syms.contains(bare_sym) { return }

	lines.append(f"define internal i64 @{bare_sym}(ptr %env, ptr %a, ptr %b) \{")
	lines.append(f"  %va = load {ty}, ptr %a")
	lines.append(f"  %vb = load {ty}, ptr %b")
	lines.append(f"  %lt = icmp {lt_op} {ty} %va, %vb")
	lines.append(f"  %gt = icmp {gt_op} {ty} %va, %vb")
	lines.append("  %lt64 = zext i1 %lt to i64")
	lines.append("  %gt64 = zext i1 %gt to i64")
	lines.append("  %r = sub i64 %gt64, %lt64")
	lines.append("  ret i64 %r")
	lines.append("}")
}

fn emit_float_cmp(
	syms &IrSymIndex, var lines &List[String], bare_sym, ty &String
) Void {
	if not syms.arg_syms.contains(bare_sym) { return }

	lines.append(f"define internal i64 @{bare_sym}(ptr %env, ptr %a, ptr %b) \{")
	lines.append(f"  %va = load {ty}, ptr %a")
	lines.append(f"  %vb = load {ty}, ptr %b")
	lines.append(f"  %lt = fcmp olt {ty} %va, %vb")
	lines.append(f"  %gt = fcmp ogt {ty} %va, %vb")
	lines.append(f"  %an = fcmp uno {ty} %va, %va")
	lines.append(f"  %bn = fcmp uno {ty} %vb, %vb")
	lines.append("  %lb = or i1 %lt, %bn")
	lines.append("  %ga = or i1 %gt, %an")
	lines.append("  %l = select i1 %an, i1 false, i1 %lb")
	lines.append("  %g = select i1 %bn, i1 false, i1 %ga")
	lines.append("  %l64 = zext i1 %l to i64")
	lines.append("  %g64 = zext i1 %g to i64")
	lines.append("  %r = sub i64 %g64, %l64")
	lines.append("  ret i64 %r")
	lines.append("}")
}

// The sort of each (element type, comparator code) a `list.sort_cmp` of a closure built
// in the same function asks for.
fn emit_generated_sorts(
	ctx &EmitCtx, module &MirModule, func_indices &List[Int], var lines &List[String]
) Void {
	var done = Set[String]()

	for fi in func_indices {
		f := module.funcs[fi]
		if f.is_extern or f.blocks.is_empty() { continue }

		for blk in f.blocks {
			for id in blk.insts {
				i := id.to_int()
				if f.ops[i] != MOP_LIST_SORT_CMP { continue }

				cv := f.b[i].to_int()
				if f.ops[cv] != MOP_CLOSURE { continue }

				et := list_elem_ty(module, f.tys[f.a[i].to_int()])
				g := f.a[cv].to_int()
				k := ctx_sort_key(ctx, module, et, g)
				if done.contains(k) { continue }

				done.add(k.clone())

				var prelude = List[String]()
				emit_stack_region(prelude)
				emit_unwinding_address(prelude)
				emit_sort_functions(
					k, llvm_ty_ctx(ctx, module, et), ctx_fn_sym(ctx, module, g),
					prelude, alloc_fn(module), free_fn(module), lines
				)
			}
		}
	}
}

type SortThunkItem {
	sym, bare String
	et UInt32
}

// For each list element type, the function the runtime sort calls with the compare
// closure: it loads the two elements and calls `compare(a, b)`.
fn emit_sort_thunks(
	ctx &EmitCtx, module &MirModule, syms &IrSymIndex, var lines &List[String]
) Void {
	if not syms.has_sortcmp { return }

	var done = Set[String]()
	var items = List[SortThunkItem]()

	for et in module.list_elems {
		if et == MIR_TY_VOID { continue }

		sym := ctx_sort_cmp_sym(ctx, module, et)
		bare := sym.slice(1, sym.length())
		if done.contains(bare) or not syms.arg_syms.contains(bare) { continue }

		done.add(bare.clone())
		items.append(SortThunkItem(sym: sym, bare: bare, et: et))
	}

	items.sort((a, b) => a.bare.compare(b.bare))

	for item in items {
		ety := llvm_ty_ctx(ctx, module, item.et)
		lines.append(f"define internal i64 {item.sym}(ptr %env, ptr %a, ptr %b) \{")
		lines.append("  %fp = load ptr, ptr %env")
		lines.append("  %epp = getelementptr i8, ptr %env, i64 8")
		lines.append("  %ep_raw = load ptr, ptr %epp")
		lines.append("  %epi = ptrtoint ptr %ep_raw to i64")
		lines.append("  %epm = and i64 %epi, -2")
		lines.append("  %ep = inttoptr i64 %epm to ptr")
		lines.append(f"  %va = load {ety}, ptr %a")
		lines.append(f"  %vb = load {ety}, ptr %b")
		lines.append(f"  %r = call i64 %fp(ptr %ep, {ety} %va, {ety} %vb)")
		lines.append("  ret i64 %r")
		lines.append("}")
	}
}

// A helper is defined only when the code above refers to it.
fn emit_scalar_cmps(syms &IrSymIndex, var lines &List[String]) Void {
	if not syms.has_cmp { return }

	emit_int_cmp(syms, lines, ".ms_cmp_i8", "i8", "slt", "sgt")
	emit_int_cmp(syms, lines, ".ms_cmp_i16", "i16", "slt", "sgt")
	emit_int_cmp(syms, lines, ".ms_cmp_i32", "i32", "slt", "sgt")
	emit_int_cmp(syms, lines, ".ms_cmp_u8", "i8", "ult", "ugt")
	emit_int_cmp(syms, lines, ".ms_cmp_u16", "i16", "ult", "ugt")
	emit_int_cmp(syms, lines, ".ms_cmp_u32", "i32", "ult", "ugt")
	emit_int_cmp(syms, lines, ".ms_cmp_u64", "i64", "ult", "ugt")
	emit_float_cmp(syms, lines, ".ms_cmp_f32", "float")
	emit_float_cmp(syms, lines, ".ms_cmp_f64", "double")
}

fn emit_drop_slot(
	ctx &EmitCtx, module &MirModule, ty UInt32, ptr_expr, uid &String,
	var lines &List[String]
) Void {
	if ty == MIR_TY_STRING {
		lines.append(f"  call void @msrt_string_free(ptr {ptr_expr})")
		return
	}

	if mir_is_bytes(ty) {
		lines.append(f"  call void @msrt_bytes_drop(ptr {ptr_expr})")
		return
	}

	if ty >= MIR_TY_LIST_BASE and ty < MIR_TY_MAP_BASE {
		ed := ctx_type_desc_sym(ctx, module, list_elem_ty(module, ty))
		lines.append(f"  call void @msrt_list_drop(ptr {ptr_expr}, ptr {ed})")
		return
	}

	if ty >= MIR_TY_MAP_BASE and ty < MIR_TY_PROMISE_BASE {
		mi := map_or_set_idx(ty)
		kd := ctx_type_desc_sym(ctx, module, module.map_keys[mi])
		vd := ctx_type_desc_sym(ctx, module, module.map_vals[mi])
		lines.append(f"  call void @msrt_map_drop(ptr {ptr_expr}, ptr {kd}, ptr {vd})")
		return
	}

	if ty >= MIR_TY_STRUCT_BASE and ty < MIR_TY_ENUM_BASE {
		si := (ty - MIR_TY_STRUCT_BASE).to_int()
		st := module.structs[si]

		if st.is_iface {
			idrop := f"__iface_drop_{si}"
			if ctx_has_mir_func(ctx, module, idrop) {
				lines.append(
					f"  call void {ctx_fn_sym_by_name(ctx, idrop)}(ptr {ptr_expr})"
				)
			}
		} else if st.is_word and not st.is_foreign {
			lines.append(f"  %dw_{uid} = load ptr, ptr {ptr_expr}")
			lines.append(f"  %dn_{uid} = icmp ne ptr %dw_{uid}, null")
			lines.append(f"  br i1 %dn_{uid}, label %dwr_{uid}, label %dwd_{uid}")
			lines.append(f"dwr_{uid}:")
			lines.append(f"  call void @msrt_obj_drop(ptr %dw_{uid})")
			lines.append(f"  br label %dwd_{uid}")
			lines.append(f"dwd_{uid}:")
		} else if struct_needs_drop(module, si) {
			lines.append(f"  call void {ctx_drop_struct_sym(ctx, si)}(ptr {ptr_expr})")
		}

		return
	}

	if ty >= MIR_TY_FN_BASE and ty < MIR_TY_RESULT_BASE {
		if ctx_has_mir_func(ctx, module, "__fn_slot_drop") {
			lines.append(
				f"  call void {ctx_fn_sym_by_name(ctx, "__fn_slot_drop")}(ptr {ptr_expr})"
			)
		}
		return
	}

	if ty >= MIR_TY_ENUM_BASE and ty < MIR_TY_LIST_BASE {
		ei := (ty - MIR_TY_ENUM_BASE).to_int()
		if enum_needs_drop(module, ei) {
			lines.append(f"  call void {ctx_drop_enum_sym(ctx, ei)}(ptr {ptr_expr})")
		}
		return
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		inner := ty - MIR_TY_NULLABLE_BASE
		boxed := is_boxed_opt(module, ty)
		if not boxed and not type_needs_drop(module, inner) { return }

		// A boxed optional is the address of a block: drop the payload there, then free
		// it.
		if boxed {
			lines.append(f"  %nb_{uid} = load ptr, ptr {ptr_expr}")
			lines.append(f"  %nz_{uid} = icmp ne ptr %nb_{uid}, null")
			lines.append(f"  br i1 %nz_{uid}, label %nr_{uid}, label %nd_{uid}")
			lines.append(f"nr_{uid}:")
			emit_drop_slot(ctx, module, inner, f"%nb_{uid}", f"{uid}_n", lines)
			lines.append(f"  call void @{free_fn(module)}(ptr %nb_{uid})")
			lines.append(f"  br label %nd_{uid}")
			lines.append(f"nd_{uid}:")
			return
		}

		nt := llvm_ty_ctx(ctx, module, ty)
		lines.append(f"  %nt_{uid} = getelementptr {nt}, ptr {ptr_expr}, i32 0, i32 0")
		lines.append(f"  %nh_{uid} = load i1, ptr %nt_{uid}")
		lines.append(f"  br i1 %nh_{uid}, label %nr_{uid}, label %nd_{uid}")
		lines.append(f"nr_{uid}:")
		lines.append(f"  %nv_{uid} = getelementptr {nt}, ptr {ptr_expr}, i32 0, i32 1")
		emit_drop_slot(ctx, module, inner, f"%nv_{uid}", f"{uid}_n", lines)
		lines.append(f"  br label %nd_{uid}")
		lines.append(f"nd_{uid}:")
		return
	}

	if ty >= MIR_TY_RESULT_BASE {
		ok_ty := mir_result_ok(module, ty)
		err_ty := mir_result_err(module, ty)
		ok_d := type_needs_drop(module, ok_ty)
		err_d := type_needs_drop(module, err_ty)
		if not ok_d and not err_d { return }

		rt := llvm_ty_ctx(ctx, module, ty)
		lines.append(f"  %rt_{uid} = getelementptr {rt}, ptr {ptr_expr}, i32 0, i32 0")
		lines.append(f"  %ro_{uid} = load i1, ptr %rt_{uid}")
		lines.append(f"  br i1 %ro_{uid}, label %rok_{uid}, label %rer_{uid}")
		lines.append(f"rok_{uid}:")

		if ok_d {
			lines.append(
				f"  %rv_{uid} = getelementptr {rt}, ptr {ptr_expr}, i32 0, i32 1"
			)
			emit_drop_slot(ctx, module, ok_ty, f"%rv_{uid}", f"{uid}_ok", lines)
		}

		lines.append(f"  br label %rd_{uid}")
		lines.append(f"rer_{uid}:")

		if err_d {
			lines.append(
				f"  %re_{uid} = getelementptr {rt}, ptr {ptr_expr}, i32 0, i32 2"
			)
			emit_drop_slot(ctx, module, err_ty, f"%re_{uid}", f"{uid}_er", lines)
		}

		lines.append(f"  br label %rd_{uid}")
		lines.append(f"rd_{uid}:")
	}
}

fn emit_glue_drop_stack_check(sym, arg &String, var lines &List[String]) Void {
	emit_stack_region(lines)
	lines.append(f"  %glc = add i64 %frg, {MS_STACK_REGION - MS_STACK_CELL_LIMIT}")
	lines.append("  %glp = inttoptr i64 %glc to ptr")
	lines.append("  %glv = load i64, ptr %glp")
	lines.append("  %glm = add i64 %glv, 4096")
	lines.append("  %glow = icmp ult i64 %fsp, %glm")
	lines.append("  br i1 %glow, label %grow, label %gbody")
	lines.append("grow:")
	lines.append(f"  call void @msrt_task_grow(ptr {sym}, ptr {arg})")
	lines.append("  ret void")
	lines.append("gbody:")
}

fn emit_glue_copy_stack_check(shim_sym &String, var lines &List[String]) Void {
	emit_stack_region(lines)
	lines.append(f"  %glc = add i64 %frg, {MS_STACK_REGION - MS_STACK_CELL_LIMIT}")
	lines.append("  %glp = inttoptr i64 %glc to ptr")
	lines.append("  %glv = load i64, ptr %glp")
	lines.append("  %glm = add i64 %glv, 4096")
	lines.append("  %glow = icmp ult i64 %fsp, %glm")
	lines.append("  br i1 %glow, label %grow, label %gbody")
	lines.append("grow:")
	lines.append("  %gargs = alloca { ptr, ptr }")
	lines.append("  %gp0 = getelementptr { ptr, ptr }, ptr %gargs, i32 0, i32 0")
	lines.append("  store ptr %src, ptr %gp0")
	lines.append("  %gp1 = getelementptr { ptr, ptr }, ptr %gargs, i32 0, i32 1")
	lines.append("  store ptr %dst, ptr %gp1")
	lines.append(f"  call void @msrt_task_grow(ptr {shim_sym}, ptr %gargs)")
	lines.append("  ret void")
	lines.append("gbody:")
}

fn emit_glue_copy_shim(shim_sym, target_sym &String, var lines &List[String]) Void {
	lines.append(f"define internal void {shim_sym}(ptr %gargs) \{")
	lines.append("  %gp0 = getelementptr { ptr, ptr }, ptr %gargs, i32 0, i32 0")
	lines.append("  %src = load ptr, ptr %gp0")
	lines.append("  %gp1 = getelementptr { ptr, ptr }, ptr %gargs, i32 0, i32 1")
	lines.append("  %dst = load ptr, ptr %gp1")
	lines.append(f"  call void {target_sym}(ptr %src, ptr %dst)")
	lines.append("  ret void")
	lines.append("}")
}

fn emit_drop_glue_funcs(ctx &EmitCtx, module &MirModule, var lines &List[String]) Void {
	var emitted_drops = Set[String]()
	var emitted_copies = Set[String]()
	var s_order = (0..module.structs.length().to_int_wrapping()).map(i => i)

	if ctx.multi {
		s_names := (0..module.structs.length().to_int_wrapping()).map(
			i => ctx_struct_name(ctx, module, i)
		)

		s_order.sort(
			(a, b) => {
				cmp := s_names[a].compare(s_names[b])
				if cmp != 0 { return cmp } return (a - b)
			}
		)
	}

	for si in s_order {
		st := module.structs[si]
		if st.is_iface or st.is_word or not struct_needs_drop(module, si) { continue }

		sname := ctx_struct_name(ctx, module, si)
		dsym := ctx_drop_struct_sym(ctx, si)
		cstem := if ctx.multi { sname.clone() } else { f"{si}" }
		csym := f"@.copy_struct.{cstem}"
		cgrow := f"@.copy_struct_grow.{cstem}"
		dlink := if ctx.multi { "" } else { "internal " }
		rec := (
			module.uses_runtime
			and type_is_recursive(module, MIR_TY_STRUCT_BASE + (si.to_uint32() or 0))
		)
		attrs := if rec {
			" nounwind noinline \"frame-pointer\"=\"non-leaf\""
		} else {
			""
		}

		if not emitted_drops.contains(dsym) {
			emitted_drops.add(dsym.clone())
			lines.append(f"define {dlink}void {dsym}(ptr %slot){attrs} \{")
			if rec {
				emit_glue_drop_stack_check(dsym, "%slot", lines)
			}

			for fi in 0..st.field_types.length().to_int_wrapping() {
				if struct_field_unowned(st, fi) { continue }

				ft := st.field_types[fi]
				if not type_needs_drop(module, ft) { continue }

				lines.append(
					f"  %f{fi} = getelementptr %struct.{sname}, ptr %slot, i32 0, i32 {fi}"
				)
				emit_drop_slot(ctx, module, ft, f"%f{fi}", f"s_{cstem}_{fi}", lines)
			}

			lines.append("  ret void")
			lines.append("}")
		}

		if not emitted_copies.contains(csym) {
			emitted_copies.add(csym.clone())
			lines.append(f"define internal void {csym}(ptr %src, ptr %dst){attrs} \{")
			if rec {
				emit_glue_copy_stack_check(cgrow, lines)
			}
			lines.append(f"  %whole = load %struct.{sname}, ptr %src")
			lines.append(f"  store %struct.{sname} %whole, ptr %dst")

			for fi in 0..st.field_types.length().to_int_wrapping() {
				if struct_field_unowned(st, fi) { continue }

				ft := st.field_types[fi]
				if not type_needs_drop(module, ft) { continue }

				lines.append(
					f"  %cs{fi} = getelementptr %struct.{sname}, ptr %src, i32 0, i32 {fi}"
				)
				lines.append(
					f"  %cd{fi} = getelementptr %struct.{sname}, ptr %dst, i32 0, i32 {fi}"
				)
				lines.append(
					f"  call void @msrt_slot_copy(ptr {ctx_type_desc_sym(ctx, module, ft)}, ptr %cs{fi}, ptr %cd{fi})"
				)
			}

			lines.append("  ret void")
			lines.append("}")
			if rec {
				emit_glue_copy_shim(cgrow, csym, lines)
			}
		}
	}

	var e_order = (0..module.enums.length().to_int_wrapping()).map(i => i)

	if ctx.multi {
		e_names := (0..module.enums.length().to_int_wrapping()).map(
			i => ctx_enum_name(ctx, module, i)
		)

		e_order.sort(
			(a, b) => {
				cmp := e_names[a].compare(e_names[b])
				if cmp != 0 { return cmp } return (a - b)
			}
		)
	}

	for ei in e_order {
		if not enum_needs_drop(module, ei) { continue }

		en := module.enums[ei]
		ename := ctx_enum_name(ctx, module, ei)
		edsym := ctx_drop_enum_sym(ctx, ei)
		edlink := if ctx.multi { "" } else { "internal " }
		erec := (
			module.uses_runtime
			and type_is_recursive(module, MIR_TY_ENUM_BASE + (ei.to_uint32() or 0))
		)
		eattrs := if erec {
			" nounwind noinline \"frame-pointer\"=\"non-leaf\""
		} else {
			""
		}

		if not emitted_drops.contains(edsym) {
			emitted_drops.add(edsym.clone())
			lines.append(f"define {edlink}void {edsym}(ptr %slot){eattrs} \{")
			if erec {
				emit_glue_drop_stack_check(edsym, "%slot", lines)
			}

			// A boxed enum's slot holds the block's address, and dropping frees the
			// block. A value that ends in another block of its own kind (a list-shaped
			// tree) is dropped in a loop along that last field, so its depth does not
			// use the stack.
			var base = "%slot"
			foffs := if en.boxed { boxed_field_offsets(module, en) } else { [] }

			if en.boxed {
				lines.append("  %cur = alloca ptr")
				lines.append("  %first = load ptr, ptr %slot")
				lines.append("  store ptr %first, ptr %cur")
				lines.append("  br label %loop")
				lines.append("loop:")
				lines.append("  %blk = load ptr, ptr %cur")
				lines.append("  %isnull = icmp eq ptr %blk, null")
				lines.append("  br i1 %isnull, label %done, label %live")
				lines.append("live:")
				base = "%blk"
			}

			lines.append(
				f"  %tp = getelementptr %enum.{ename}, ptr {base}, i32 0, i32 0"
			)
			lines.append("  %tag = load i32, ptr %tp")
			lines.append("  switch i32 %tag, label %done [")
			for ci in 0..en.case_names.length().to_int_wrapping() {
				lines.append(f"    i32 {ci}, label %c{ci}")
			}
			lines.append("  ]")

			for ci in 0..en.case_names.length().to_int_wrapping() {
				lines.append(f"c{ci}:")

				start := en.case_flat_offsets[ci].to_int()
				end := if ci + 1 < en.case_flat_offsets.length().to_int_wrapping() {
					en.case_flat_offsets[ci + 1].to_int()
				} else {
					en.flat_field_types.length().to_int_wrapping()
				}
				ety := MIR_TY_ENUM_BASE + (ei.to_uint32() or 0)
				tail := if en.boxed and end > start and en.flat_field_types[end - 1] == ety {
					end - 1
				} else {
					-1
				}

				for fi in start..end {
					ft := en.flat_field_types[fi]
					if fi == tail or not type_needs_drop(module, ft) { continue }

					if en.boxed {
						lines.append(
							f"  %ef{fi} = getelementptr i8, ptr {base}, i64 {foffs[fi]}"
						)
					} else {
						lines.append(
							f"  %ef{fi} = getelementptr %enum.{ename}, ptr {base}, i32 0, i32 {fi + 1}"
						)
					}

					emit_drop_slot(ctx, module, ft, f"%ef{fi}", f"e{ei}_{fi}", lines)
				}

				if tail >= 0 {
					lines.append(
						f"  %tl{ci} = getelementptr i8, ptr {base}, i64 {foffs[tail]}"
					)
					lines.append(f"  %nx{ci} = load ptr, ptr %tl{ci}")
					lines.append(f"  store ptr %nx{ci}, ptr %cur")
					lines.append(f"  call void @{free_fn(module)}(ptr {base})")
					lines.append("  br label %loop")
				} else if en.boxed and end > start {
					lines.append(f"  call void @{free_fn(module)}(ptr {base})")
					lines.append("  br label %done")
				} else {
					lines.append("  br label %done")
				}
			}

			lines.append("done:")
			lines.append("  ret void")
			lines.append("}")
		}

		ecstem := if ctx.multi { ename.clone() } else { f"{ei}" }
		ecsym := f"@.copy_enum.{ecstem}"

		if not emitted_copies.contains(ecsym) {
			emitted_copies.add(ecsym.clone())
			emit_enum_copy(ctx, module, ei, erec, lines)
		}
	}
}

// Copies the field in `src` of type `ty` into `dst` through the type's own descriptor.
fn emit_field_copy(
	ctx &EmitCtx, module &MirModule, ty UInt32, src, dst &String,
	var lines &List[String]
) Void {
	lines.append(
		f"  call void @msrt_slot_copy(ptr {ctx_type_desc_sym(ctx, module, ty)}, ptr {src}, ptr {dst})"
	)
}

// The copy of a value of enum `ei`: what its payloads own is copied by their
// descriptors, and a boxed enum gets a block of its own.
fn emit_enum_copy(
	ctx &EmitCtx, module &MirModule, ei Int, rec Bool, var lines &List[String]
) Void {
	en := module.enums[ei]
	ename := ctx_enum_name(ctx, module, ei)
	ecstem := if ctx.multi { ename.clone() } else { f"{ei}" }
	ecsym := f"@.copy_enum.{ecstem}"
	ecgrow := f"@.copy_enum_grow.{ecstem}"
	attrs := if rec {
		" nounwind noinline \"frame-pointer\"=\"non-leaf\""
	} else {
		""
	}
	lines.append(f"define internal void {ecsym}(ptr %src, ptr %dst){attrs} \{")
	if rec {
		emit_glue_copy_stack_check(ecgrow, lines)
	}

	foffs := if en.boxed { boxed_field_offsets(module, en) } else { [] }
	var from = "%src"
	var to = "%dst"

	if en.boxed {
		lines.append("  %first = load ptr, ptr %src")
		lines.append("  %isnull = icmp eq ptr %first, null")
		lines.append("  br i1 %isnull, label %empty, label %live")
		lines.append("empty:")
		lines.append("  store ptr null, ptr %dst")
		lines.append("  ret void")
		lines.append("live:")
		from = "%first"
	} else {
		lines.append(f"  %whole = load %enum.{ename}, ptr %src")
		lines.append(f"  store %enum.{ename} %whole, ptr %dst")
	}

	lines.append(f"  %tp = getelementptr %enum.{ename}, ptr {from}, i32 0, i32 0")
	lines.append("  %tag = load i32, ptr %tp")
	lines.append("  switch i32 %tag, label %done [")
	for ci in 0..en.case_names.length().to_int_wrapping() {
		lines.append(f"    i32 {ci}, label %c{ci}")
	}
	lines.append("  ]")

	for ci in 0..en.case_names.length().to_int_wrapping() {
		lines.append(f"c{ci}:")

		start := en.case_flat_offsets[ci].to_int()
		end := if ci + 1 < en.case_flat_offsets.length().to_int_wrapping() {
			en.case_flat_offsets[ci + 1].to_int()
		} else {
			en.flat_field_types.length().to_int_wrapping()
		}

		// A case with no fields is a shared static block the drop never frees, so a
		// copy reuses it.
		if en.boxed and end == start {
			lines.append(f"  store ptr {from}, ptr %dst")
			lines.append("  br label %done")
			continue
		}

		if en.boxed {
			size := boxed_case_size(module, en, ci)
			lines.append(f"  %nb{ci} = call ptr @{alloc_fn(module)}(i64 {size})")
			lines.append(
				f"  call void @llvm.memcpy.p0.p0.i64(ptr %nb{ci}, ptr {from}, i64 {size}, i1 false)"
			)
			to = f"%nb{ci}"
			lines.append(f"  store ptr %nb{ci}, ptr %dst")
		}

		for fi in start..end {
			ft := en.flat_field_types[fi]
			if not type_needs_drop(module, ft) { continue }

			if en.boxed {
				lines.append(
					f"  %cs{fi} = getelementptr i8, ptr {from}, i64 {foffs[fi]}"
				)
				lines.append(f"  %cd{fi} = getelementptr i8, ptr {to}, i64 {foffs[fi]}")
			} else {
				lines.append(
					f"  %cs{fi} = getelementptr %enum.{ename}, ptr {from}, i32 0, i32 {fi + 1}"
				)
				lines.append(
					f"  %cd{fi} = getelementptr %enum.{ename}, ptr {to}, i32 0, i32 {fi + 1}"
				)
			}

			emit_field_copy(ctx, module, ft, f"%cs{fi}", f"%cd{fi}", lines)
		}

		lines.append("  br label %done")
	}

	lines.append("done:")
	lines.append("  ret void")
	lines.append("}")
	if rec {
		emit_glue_copy_shim(ecgrow, ecsym, lines)
	}
}

// The copy of a nullable or result value: the payload that is present is copied by its
// descriptor.
fn emit_option_copy(
	ctx &EmitCtx, module &MirModule, ty UInt32, tstem &String, var lines &List[String]
) Void {
	lines.append(f"define internal void @.copy_t.{tstem}(ptr %src, ptr %dst) \{")

	if ty >= MIR_TY_NULLABLE_BASE {
		inner := ty - MIR_TY_NULLABLE_BASE

		if is_boxed_opt(module, ty) {
			size := layout_of(module, inner).size
			lines.append("  %blk = load ptr, ptr %src")
			lines.append("  %isnull = icmp eq ptr %blk, null")
			lines.append("  br i1 %isnull, label %empty, label %live")
			lines.append("empty:")
			lines.append("  store ptr null, ptr %dst")
			lines.append("  ret void")
			lines.append("live:")
			lines.append(f"  %nb = call ptr @{alloc_fn(module)}(i64 {size})")
			emit_field_copy(ctx, module, inner, "%blk", "%nb", lines)
			lines.append("  store ptr %nb, ptr %dst")
			lines.append("  ret void")
			lines.append("}")
			return
		}

		nt := llvm_ty_ctx(ctx, module, ty)
		lines.append(f"  %whole = load {nt}, ptr %src")
		lines.append(f"  store {nt} %whole, ptr %dst")
		lines.append(f"  %ft = getelementptr {nt}, ptr %src, i32 0, i32 0")
		lines.append("  %has = load i1, ptr %ft")
		lines.append("  br i1 %has, label %some, label %done")
		lines.append("some:")
		lines.append(f"  %vs = getelementptr {nt}, ptr %src, i32 0, i32 1")
		lines.append(f"  %vd = getelementptr {nt}, ptr %dst, i32 0, i32 1")
		emit_field_copy(ctx, module, inner, "%vs", "%vd", lines)
		lines.append("  br label %done")
		lines.append("done:")
		lines.append("  ret void")
		lines.append("}")
		return
	}

	ok_ty := mir_result_ok(module, ty)
	err_ty := mir_result_err(module, ty)
	rt := llvm_ty_ctx(ctx, module, ty)
	lines.append(f"  %whole = load {rt}, ptr %src")
	lines.append(f"  store {rt} %whole, ptr %dst")
	lines.append(f"  %ft = getelementptr {rt}, ptr %src, i32 0, i32 0")
	lines.append("  %ok = load i1, ptr %ft")
	lines.append("  br i1 %ok, label %rok, label %rer")
	lines.append("rok:")

	if type_needs_drop(module, ok_ty) {
		lines.append(f"  %os = getelementptr {rt}, ptr %src, i32 0, i32 1")
		lines.append(f"  %od = getelementptr {rt}, ptr %dst, i32 0, i32 1")
		emit_field_copy(ctx, module, ok_ty, "%os", "%od", lines)
	}

	lines.append("  br label %done")
	lines.append("rer:")

	if type_needs_drop(module, err_ty) {
		lines.append(f"  %es = getelementptr {rt}, ptr %src, i32 0, i32 2")
		lines.append(f"  %ed = getelementptr {rt}, ptr %dst, i32 0, i32 2")
		emit_field_copy(ctx, module, err_ty, "%es", "%ed", lines)
	}

	lines.append("  br label %done")
	lines.append("done:")
	lines.append("  ret void")
	lines.append("}")
}

// Defines the `@.desc_t.N` descriptors the code names: the types `type_desc_sym` has no
// fixed descriptor for. The runtime lays maps, lists and sets out from these, so each
// holds the type's true size, alignment and drop.
fn emit_type_descs(ctx &EmitCtx, module &MirModule, var lines &List[String]) Void {
	var done = Set[UInt32]()
	var start = 0
	var need_slot_eq_hash = false

	while start < lines.length().to_int_wrapping() {
		fresh := (start..lines.length().to_int_wrapping()).map(at => lines[at].clone())
		start = lines.length().to_int_wrapping()

		parts := fresh.join("\n").split("@.desc_t.")

		for pi in 1..parts.length().to_int_wrapping() {
			ty := leading_number(parts[pi])
			if done.contains(ty) { continue }

			done.add(ty)
			if emit_type_desc(ctx, module, ty, lines) {
				need_slot_eq_hash = true
			}
		}
	}

	if need_slot_eq_hash {
		lines.append("declare i1 @ms_slot_equal(ptr, ptr, ptr)")
		lines.append("declare i64 @ms_slot_hash(ptr, ptr)")
	}
}

fn leading_number(text &String) UInt32 {
	var digits = ""

	for c in text.chars() {
		if not "0123456789".contains(c) { break }

		digits += c
	}

	return (digits.parse_int() or 0).to_uint32() or 0
}

fn emit_opt_eq_hash(
	ctx &EmitCtx, module &MirModule, ty UInt32, tstem &String, var lines &List[String]
) Bool {
	inner := ty - MIR_TY_NULLABLE_BASE
	boxed := is_boxed_opt(module, ty)
	inner_desc := ctx_type_desc_sym(ctx, module, inner)
	inner_lay := layout_of(module, inner)
	al := if inner_lay.align > 1 { inner_lay.align } else { 1 }
	payload_off := ((1 + al - 1) / al) * al
	lines.append(f"define internal i8 @.eq_t.{tstem}(ptr %a, ptr %b) \{")

	if boxed {
		lines.append("  %pa = load ptr, ptr %a")
		lines.append("  %pb = load ptr, ptr %b")
		lines.append("  %na = icmp eq ptr %pa, null")
		lines.append("  %nb = icmp eq ptr %pb, null")
		lines.append("  %both_null = and i1 %na, %nb")
		lines.append("  br i1 %both_null, label %ret_true, label %chk_either")
		lines.append("chk_either:")
		lines.append("  %either_null = or i1 %na, %nb")
		lines.append("  br i1 %either_null, label %ret_false, label %cmp_inner")
		lines.append("cmp_inner:")
		lines.append(
			f"  %eq = call i1 @ms_slot_equal(ptr {inner_desc}, ptr %pa, ptr %pb)"
		)
		lines.append("  %eq8 = zext i1 %eq to i8")
		lines.append("  ret i8 %eq8")
		lines.append("ret_true:")
		lines.append("  ret i8 1")
		lines.append("ret_false:")
		lines.append("  ret i8 0")
	} else {
		lines.append("  %ta = load i8, ptr %a")
		lines.append("  %tb = load i8, ptr %b")
		lines.append("  %ba = icmp ne i8 %ta, 0")
		lines.append("  %bb = icmp ne i8 %tb, 0")
		lines.append("  %same = icmp eq i1 %ba, %bb")
		lines.append("  br i1 %same, label %same_tag, label %ret_false")
		lines.append("same_tag:")
		lines.append("  br i1 %ba, label %both_some, label %ret_true")
		lines.append("both_some:")

		if inner == MIR_TY_VOID {
			lines.append("  ret i8 1")
		} else {
			lines.append(f"  %pa = getelementptr i8, ptr %a, i64 {payload_off}")
			lines.append(f"  %pb = getelementptr i8, ptr %b, i64 {payload_off}")
			lines.append(
				f"  %eq = call i1 @ms_slot_equal(ptr {inner_desc}, ptr %pa, ptr %pb)"
			)
			lines.append("  %eq8 = zext i1 %eq to i8")
			lines.append("  ret i8 %eq8")
		}

		lines.append("ret_true:")
		lines.append("  ret i8 1")
		lines.append("ret_false:")
		lines.append("  ret i8 0")
	}

	lines.append("}")
	lines.append(f"define internal i64 @.hash_t.{tstem}(ptr %a) \{")

	if boxed {
		lines.append("  %p = load ptr, ptr %a")
		lines.append("  %is_null = icmp eq ptr %p, null")
		lines.append("  br i1 %is_null, label %ret_null, label %hash_some")
		lines.append("hash_some:")
		lines.append(f"  %h = call i64 @ms_slot_hash(ptr {inner_desc}, ptr %p)")
		lines.append("  %m = xor i64 %h, -7046029254386353131")
		lines.append("  ret i64 %m")
		lines.append("ret_null:")
		lines.append("  ret i64 0")
	} else {
		lines.append("  %t = load i8, ptr %a")
		lines.append("  %is_some = icmp ne i8 %t, 0")
		lines.append("  br i1 %is_some, label %hash_some, label %ret_null")
		lines.append("hash_some:")

		if inner == MIR_TY_VOID {
			lines.append("  ret i64 1")
		} else {
			lines.append(f"  %p = getelementptr i8, ptr %a, i64 {payload_off}")
			lines.append(f"  %h = call i64 @ms_slot_hash(ptr {inner_desc}, ptr %p)")
			lines.append("  %m = xor i64 %h, -7046029254386353131")
			lines.append("  ret i64 %m")
		}

		lines.append("ret_null:")
		lines.append("  ret i64 0")
	}

	lines.append("}")
	return boxed or inner != MIR_TY_VOID
}

fn emit_type_desc_named(
	ctx &EmitCtx, module &MirModule, ty UInt32, sym &String, external Bool,
	var lines &List[String]
) Bool {
	lay := layout_of(module, ty)
	tstem := if external {
		sym.slice(1, sym.length())
	} else {
		f"{ty}"
	}
	var drop = "ptr null"
	var copy = "ptr null"
	var eq = "ptr null"
	var hash = "ptr null"
	var kind = 6
	var used_slot_rt = false

	if type_needs_drop(module, ty) {
		lines.append(f"define internal void @.drop_t.{tstem}(ptr %slot) \{")
		emit_drop_slot(ctx, module, ty, "%slot", f"t_{tstem}", lines)
		lines.append("  ret void")
		lines.append("}")
		drop = f"ptr @.drop_t.{tstem}"
		kind = 10

		if ty >= MIR_TY_RESULT_BASE {
			emit_option_copy(ctx, module, ty, tstem, lines)
			copy = f"ptr @.copy_t.{tstem}"
		} else if ty >= MIR_TY_FN_BASE and ty < MIR_TY_RESULT_BASE {
			lines.append(
				f"define internal void @.copy_t.{tstem}(ptr %src, ptr %dst) \{"
			)
			lines.append("  %fp = load i64, ptr %src")
			lines.append("  store i64 %fp, ptr %dst")
			lines.append("  %es = getelementptr i8, ptr %src, i64 8")
			lines.append("  %ep = load i64, ptr %es")
			lines.append("  %ed = getelementptr i8, ptr %dst, i64 8")
			lines.append("  %eb = and i64 %ep, 1")
			lines.append("  %eh = icmp ne i64 %eb, 0")
			lines.append("  br i1 %eh, label %chk, label %shallow")
			lines.append("chk:")
			lines.append("  %oi = sub i64 %ep, 17")
			lines.append("  %op = inttoptr i64 %oi to ptr")
			lines.append("  %cf = load ptr, ptr %op")
			lines.append("  %ch = icmp ne ptr %cf, null")
			lines.append("  br i1 %ch, label %clone, label %shallow")
			lines.append("clone:")
			lines.append("  %no = call i64 %cf(ptr %op)")
			lines.append("  %ne = add i64 %no, 16")
			lines.append("  %nt = or i64 %ne, 1")
			lines.append("  store i64 %nt, ptr %ed")
			lines.append("  ret void")
			lines.append("shallow:")
			lines.append("  %ec = and i64 %ep, -2")
			lines.append("  store i64 %ec, ptr %ed")
			lines.append("  ret void")
			lines.append("}")
			copy = f"ptr @.copy_t.{tstem}"
		}
	}

	if ty >= MIR_TY_NULLABLE_BASE {
		used_slot_rt = emit_opt_eq_hash(ctx, module, ty, tstem, lines)
		eq = f"ptr @.eq_t.{tstem}"
		hash = f"ptr @.hash_t.{tstem}"
	}

	linkage := if external { "" } else { "private " }
	lines.append(
		f"{sym} = {linkage}unnamed_addr constant %MsTypeDesc \{ i32 {lay.size}, i32 {lay.align}, i32 {kind}, i32 0, ptr null, ptr null, {drop}, {copy}, {eq}, {hash} \}"
	)
	return used_slot_rt
}

fn emit_type_desc(
	ctx &EmitCtx, module &MirModule, ty UInt32, var lines &List[String]
) Bool {
	return emit_type_desc_named(ctx, module, ty, f"@.desc_t.{ty}", false, lines)
}

// Declarations of the LLVM intrinsics `emit_scalar_op` calls.
SCALAR_INTRINSICS := [
	"declare i64 @llvm.fshl.i64(i64, i64, i64)",
	"declare i64 @llvm.fshr.i64(i64, i64, i64)", "declare i64 @llvm.ctpop.i64(i64)",
	"declare i64 @llvm.ctlz.i64(i64, i1)", "declare i64 @llvm.cttz.i64(i64, i1)",
	"declare double @llvm.sqrt.f64(double)", "declare double @llvm.fabs.f64(double)",
	"declare double @llvm.floor.f64(double)", "declare double @llvm.ceil.f64(double)",
	"declare double @llvm.trunc.f64(double)"
]

// One runtime operation as a single LLVM instruction or intrinsic (scalar_ops.ms). A
// shift takes its count modulo 64, as the runtime's wrapper has already checked it.
fn emit_scalar_op(id UInt32, op UInt8, a, b UInt32, var lines &List[String]) Void {
	if op == MOP_BIT_AND or op == MOP_BIT_OR or op == MOP_BIT_XOR {
		name := if op == MOP_BIT_AND {
			"and"
		} else if op == MOP_BIT_OR {
			"or"
		} else {
			"xor"
		}
		lines.append(f"  %v{id} = {name} i64 %v{a}, %v{b}")
		return
	}

	if op == MOP_BIT_SHL or op == MOP_BIT_SSHR or op == MOP_BIT_USHR {
		name := if op == MOP_BIT_SHL {
			"shl"
		} else if op == MOP_BIT_SSHR {
			"ashr"
		} else {
			"lshr"
		}
		lines.append(f"  %sm{id} = and i64 %v{b}, 63")
		lines.append(f"  %v{id} = {name} i64 %v{a}, %sm{id}")
		return
	}

	if op == MOP_BIT_ROTL or op == MOP_BIT_ROTR {
		name := if op == MOP_BIT_ROTL { "fshl" } else { "fshr" }
		lines.append(
			f"  %v{id} = call i64 @llvm.{name}.i64(i64 %v{a}, i64 %v{a}, i64 %v{b})"
		)
		return
	}

	if op == MOP_WRAP_ADD or op == MOP_WRAP_SUB or op == MOP_WRAP_MUL {
		name := if op == MOP_WRAP_ADD {
			"add"
		} else if op == MOP_WRAP_SUB {
			"sub"
		} else {
			"mul"
		}
		lines.append(f"  %v{id} = {name} i64 %v{a}, %v{b}")
		return
	}

	if op == MOP_BIT_POPCNT {
		lines.append(f"  %v{id} = call i64 @llvm.ctpop.i64(i64 %v{a})")
		return
	}

	if op == MOP_BIT_CLZ or op == MOP_BIT_CTZ {
		name := if op == MOP_BIT_CLZ { "ctlz" } else { "cttz" }
		lines.append(f"  %v{id} = call i64 @llvm.{name}.i64(i64 %v{a}, i1 false)")
		return
	}

	name := if op == MOP_FABS {
		"fabs"
	} else if op == MOP_FSQRT {
		"sqrt"
	} else if op == MOP_FFLOOR {
		"floor"
	} else if op == MOP_FCEIL {
		"ceil"
	} else if op == MOP_FTRUNC {
		"trunc"
	} else {
		""
	}
	if name.is_empty() { return }

	lines.append(f"  %v{id} = call double @llvm.{name}.f64(double %v{a})")
}

// A float literal as LLVM IR spells a double: digits with a point before any exponent
// (`1e300` is not valid IR, `1.0e300` is), without separators.
fn llvm_float_text(text &String) String {
	s := text.replace("_", "").lower()
	at := s.index_of("e") or s.length()
	mantissa := s.slice(0, at)
	tail := s.slice(at, s.length())
	point := if mantissa.contains(".") { "" } else { ".0" }
	return f"{mantissa}{point}{tail}"
}
