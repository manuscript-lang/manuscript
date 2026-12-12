import (
	eval_const_int from "./check_const.ms",
	Checker from "./check_state.ms",
	HK_FN_VALUE from "./hir.ms",
	type_show from "./type_show.ms",
	TY_BOOL,
	TY_ERROR,
	TY_FLOAT32,
	TY_FLOAT64,
	TY_INT,
	TY_INT16,
	TY_INT32,
	TY_INT8,
	TY_UINT16,
	TY_UINT32,
	TY_UINT64,
	TY_UINT8,
	TY_VOID,
	is_list_ty,
	is_nullable_ty,
	is_numeric_type,
	is_struct_ty,
	nullable_inner,
	struct_idx from "./types.ms",
	AST_NONE,
	Ast,
	NK_BLOCK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_FLOAT_LIT,
	NK_MEMBER,
	NK_TYPE_APPLY,
	NK_UNARY,
	UOP_NEG,
	UOP_POS from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
	Span from "@syntax/span.ms",
)

// The operations of @std/c.ms that the compiler writes itself. Each is a bodiless
// declaration (`fn Ptr[T].read() T { ... }`) that the checker binds to the symbol
// `ms_c_<receiver>_<name>`; lowering replaces every call of it with MIR instructions,
// so no such symbol is ever linked.
export C_OP_NONE UInt8 := 0
export C_OP_ADDRESS UInt8 := 3
export C_OP_EQUALS UInt8 := 4
export C_OP_AT UInt8 := 5
export C_OP_READ UInt8 := 6
export C_OP_WRITE UInt8 := 7
export C_OP_CAST UInt8 := 8
export C_OP_AS_CONST UInt8 := 9
export C_OP_POINTER_TO UInt8 := 10
export C_OP_CONST_POINTER_TO UInt8 := 11
export C_OP_BYTES_PTR UInt8 := 12
export C_OP_LIST_PTR UInt8 := 13
export C_OP_SIZE UInt8 := 14
export C_OP_ALIGN UInt8 := 15
export C_OP_CSTR_PTR UInt8 := 16
export C_OP_CWSTR_PTR UInt8 := 17
export C_OP_CMEM_PTR UInt8 := 18
export C_OP_CFN UInt8 := 19
export C_OP_TO_FN UInt8 := 20

// The operation a bodiless declaration of @std/c.ms stands for, by its symbol, or
// `C_OP_NONE`.
export fn c_op_of(name &String) UInt8 {
	if name == "ms_c_ptr_address" or name == "ms_c_constptr_address" {
		return C_OP_ADDRESS
	}
	if name == "ms_c_ptr_equals" or name == "ms_c_constptr_equals" {
		return C_OP_EQUALS
	}
	if name == "ms_c_ptr_at" or name == "ms_c_constptr_at" { return C_OP_AT }
	if name == "ms_c_ptr_read" or name == "ms_c_constptr_read" { return C_OP_READ }
	if name == "ms_c_ptr_write" { return C_OP_WRITE }
	if name == "ms_c_ptr_cast" or name == "ms_c_constptr_cast" { return C_OP_CAST }
	if name == "ms_c_ptr_to_fn" { return C_OP_TO_FN }
	if name == "ms_c_ptr_as_const" { return C_OP_AS_CONST }
	if name == "ms_c_pointer_to" { return C_OP_POINTER_TO }
	if name == "ms_c_const_pointer_to" { return C_OP_CONST_POINTER_TO }
	if name == "ms_c_bytes_ptr" { return C_OP_BYTES_PTR }
	if name == "ms_c_list_ptr" { return C_OP_LIST_PTR }
	if name == "ms_c_c_size" { return C_OP_SIZE }
	if name == "ms_c_c_align" { return C_OP_ALIGN }
	if name == "ms_c_cstr_pointer" { return C_OP_CSTR_PTR }
	if name == "ms_c_cwstr_pointer" { return C_OP_CWSTR_PTR }
	if name == "ms_c_cmemory_pointer" { return C_OP_CMEM_PTR }
	if name == "ms_c_c_fn" { return C_OP_CFN }

	return C_OP_NONE
}

// Whether module `mi` is @std/c.ms, the one module whose bodiless operations and
// extern types are C's own.
export fn is_c_module(graph &ProjectGraph, mi Int) Bool {
	if (
		mi < 0 or mi >= graph.modules.length().to_int_wrapping()
		or not graph.modules[mi].is_stdlib
	) {
		return false
	}

	path := graph.modules[mi].path
	return path == f"{graph.stdlib_root}/c.ms" or path == f"{graph.stdlib_root}\\c.ms"
}

// A bodiless declaration's `{ ... }`.
export fn is_stub_body(ast &Ast, body UInt32) Bool {
	return ast.tag(body) == NK_BLOCK and ast.rhs(body) == 0
}

// Whether the operation reads, writes or steps over the pointed-at value, so the
// value must be one C holds in memory.
export fn c_op_needs_value(op UInt8) Bool {
	return op == C_OP_AT or op == C_OP_READ or op == C_OP_WRITE
}

// A `Ptr[T]` or `ConstPtr[T]` of @std/c.ms: a non-null C pointer that copies like a
// number.
export fn is_c_pointer(cx &Checker, ty UInt32) Bool {
	if not is_struct_ty(ty) { return false }

	sid := struct_idx(ty)
	if sid < 0 or sid >= cx.hir.structs.length().to_int_wrapping() { return false }

	return cx.hir.structs[sid].is_c_ptr
}

// The function type a value of type `ty` is called through: `F` of a `CFn[F]`, else
// `ty` itself.
export fn c_fn_signature(cx &Checker, ty UInt32) UInt32 {
	if not is_struct_ty(ty) { return ty }

	sid := struct_idx(ty)
	if sid < 0 or sid >= cx.hir.structs.length().to_int_wrapping() { return ty }

	st := cx.hir.structs[sid]
	if not st.is_c_fn or st.type_args.is_empty() { return ty }

	return st.type_args[0]
}

// A `Ptr[T]?` or `ConstPtr[T]?`: nullable C pointer (1 word in C, 0 = null).
export fn is_nullable_c_pointer(cx &Checker, ty UInt32) Bool {
	return is_nullable_ty(ty) and is_c_pointer(cx, nullable_inner(ty))
}

// Whether `ty` is a C pointer (`Ptr[T]`/`ConstPtr[T]` or its `?`) whose nested pointee
// contains a non-null `Ptr[U]`/`ConstPtr[U]` (C can write NULL through `T**`).
export fn has_non_null_nested_ptr(cx &Checker, ty UInt32) Bool {
	inner := if is_nullable_c_pointer(cx, ty) { nullable_inner(ty) } else { ty }
	if not is_c_pointer(cx, inner) { return false }

	args := cx.hir.structs[struct_idx(inner)].type_args
	if args.is_empty() { return false }
	if is_c_pointer(cx, args[0]) { return true }

	return has_non_null_nested_ptr(cx, args[0])
}

// The message for a pointer whose pointee is a pointer that cannot be null: it shows
// the whole type and the first pointee that must become nullable.
export fn nested_ptr_message(cx &Checker, ty UInt32) String {
	return nested_ptr_into(cx, ty, ty)
}

fn nested_ptr_into(cx &Checker, whole, ty UInt32) String {
	level := if is_nullable_c_pointer(cx, ty) { nullable_inner(ty) } else { ty }
	inner := cx.hir.structs[struct_idx(level)].type_args[0]
	if not is_c_pointer(cx, inner) { return nested_ptr_into(cx, whole, inner) }

	return f"nested C pointer {type_show(cx.hir, whole)} must be nullable; write {type_show(cx.hir, inner)}? inside the pointer"
}

// Whether `ty` is a valid pointee behind `Ptr[T]` / `ConstPtr[T]`.
fn c_ptr_target_ok(cx &Checker, ty UInt32, depth Int) Bool {
	if depth > 16 or ty == 0 { return false }
	if ty == TY_ERROR or ty == TY_VOID { return true }

	if is_c_pointer(cx, ty) or is_nullable_c_pointer(cx, ty) {
		inner := if is_nullable_c_pointer(cx, ty) { nullable_inner(ty) } else { ty }
		args := cx.hir.structs[struct_idx(inner)].type_args
		if args.is_empty() { return false }

		return c_ptr_target_ok(cx, args[0], depth + 1)
	}

	return (
		is_numeric_type(ty) or ty == TY_BOOL or is_c_struct(cx, ty)
		or is_opaque_extern(cx, ty)
	)
}

// A value C holds in memory: a sized number, `Int`, `Float`, `Bool`, or a C pointer
// (`Ptr`/`ConstPtr` or `?`) pointing at a valid C type.
export fn is_c_value(cx &Checker, ty UInt32) Bool {
	if is_c_pointer(cx, ty) or is_nullable_c_pointer(cx, ty) {
		inner := if is_nullable_c_pointer(cx, ty) { nullable_inner(ty) } else { ty }
		args := cx.hir.structs[struct_idx(inner)].type_args
		if args.is_empty() { return false }

		return c_ptr_target_ok(cx, args[0], 0)
	}

	return is_numeric_type(ty) or ty == TY_BOOL
}

// A value that can live behind a `Ptr[T]`/`ConstPtr[T]` for
// read/write/at/pointer_to/c_size/c_align/c_memory.
export fn is_c_pointee(cx &Checker, ty UInt32) Bool {
	return (
		(
			is_c_value(cx, ty) and not is_c_pointer(cx, ty)
			and not has_non_null_nested_ptr(cx, ty)
		)
		or is_c_struct(cx, ty)
	)
}

// Whether `ty` is an opaque user `extern type`.
fn is_opaque_extern(cx &Checker, ty UInt32) Bool {
	if not is_struct_ty(ty) { return false }

	sid := struct_idx(ty)
	if sid < 0 or sid >= cx.hir.structs.length().to_int_wrapping() { return false }

	st := cx.hir.structs[sid]
	return st.is_foreign and not st.is_c_ptr and not st.is_c_struct
}

// Unwraps `.at(...)`, `.cast[U]()`, `.as_const()` chains on an extern call argument to
// find the root `NK_CALL` or `.pointer()` `NK_CALL_EXPR` allowed in extern arg
// position.
export fn c_ptr_arg_root(ast &Ast, node UInt32) UInt32 {
	var cur = node

	while cur != AST_NONE and ast.tag(cur) == NK_CALL_EXPR {
		var callee = ast.lhs(cur)
		if ast.tag(callee) == NK_TYPE_APPLY {
			callee = ast.lhs(callee)
		}
		if ast.tag(callee) != NK_MEMBER { break }

		mname := ast.strings.get(ast.rhs(callee))
		if mname == "pointer" { return cur }
		if mname != "at" and mname != "cast" and mname != "as_const" { break }

		cur = ast.lhs(callee)
	}

	return if cur != AST_NONE and ast.tag(cur) == NK_CALL { cur } else { AST_NONE }
}

// Reports a `Ptr[T]`/`ConstPtr[T]` read, write, step (`at`), or `cast[U]` whose `T`/`U`
// C does not support, or `.pointer()` outside a direct extern call argument.
export fn check_c_op_value(
	var cx &Checker, op UInt8, call_node, rty, ret_ty UInt32, span Span
) Void {
	if op == C_OP_CSTR_PTR or op == C_OP_CWSTR_PTR or op == C_OP_CMEM_PTR {
		if call_node != cx.c_ptr_arg {
			cx.report(
				span,
				"MS3000",
				"`.pointer()` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps",
			)
		}
		return
	}

	if op == C_OP_CAST and is_c_pointer(cx, ret_ty) {
		targs := cx.hir.structs[struct_idx(ret_ty)].type_args

		if not targs.is_empty() and targs[0] != TY_ERROR {
			target := targs[0]
			if (
				not is_c_pointee(cx, target) and not is_opaque_extern(cx, target)
				and target != TY_VOID
			) {
				cx.report(
					span,
					"MS3001",
					f"pointer cast target {type_show(cx.hir, target)} is not a C type (expected a C value, C struct, opaque extern type, or Void)",
				)
			}
		}

		return
	}

	if not c_op_needs_value(op) or not is_c_pointer(cx, rty) { return }

	args := cx.hir.structs[struct_idx(rty)].type_args
	if args.is_empty() or is_c_pointee(cx, args[0]) { return }

	name := if op == C_OP_AT { "at" } else if op == C_OP_READ { "read" } else { "write" }
	cx.report(
		span,
		"MS3000",
		f"Ptr.{name} needs a pointer to a C value or C struct (sized number, Int, Float, Bool, nullable Ptr/ConstPtr, or C struct), but {type_show(cx.hir, rty)} points at {type_show(cx.hir, args[0])}",
	)
}

// `c_fn(f)`: C calls `f` through a bare address, so `f` is a top-level function (not a
// closure, which has captures C has no place to keep) whose parameters and result are
// values C can pass.
fn check_c_fn_target(var cx &Checker, args &List[UInt32], span Span) Void {
	if args.is_empty() { return }

	arg := args[0]
	if cx.hir.ty(arg) == TY_ERROR { return }

	if cx.hir.tags[arg.to_int()] != HK_FN_VALUE {
		cx.report(
			span,
			"MS3000",
			"`c_fn` needs a top-level function; C has no place to keep a closure's captures, so pass state through a `Ptr[Void]` argument",
		)
		return
	}

	target := cx.hir.funcs[cx.hir.a[arg.to_int()].to_int()].clone()
	check_c_signature(cx, "c_fn", target.param_types, target.ret_type, span)
}

// Reports each parameter and the result of a function C calls or is called through that
// is not a value C passes.
export fn check_c_signature(
	var cx &Checker, name &String, param_types &List[UInt32], rty UInt32, span Span
) Void {
	for pty in param_types {
		if pty != TY_ERROR and not is_c_value(cx, pty) {
			cx.report(
				span.clone(),
				"MS3000",
				f"`{name}` parameter type {type_show(cx.hir, pty)} is not a C value (a number, `Bool`, `Ptr`, or `ConstPtr`)",
			)
		}
	}
	if rty != TY_VOID and rty != TY_ERROR and not is_c_value(cx, rty) {
		cx.report(
			span,
			"MS3000",
			f"`{name}` result type {type_show(cx.hir, rty)} is not a C value (a number, `Bool`, `Ptr`, `ConstPtr`, or `Void`)",
		)
	}
}

// Checks call-argument-only `@std/c.ms` helpers (`pointer_to`, `const_pointer_to`,
// `bytes_ptr`, `list_ptr`) and type-argument helpers (`c_size`, `c_align`).
export fn check_c_fn_call(
	var cx &Checker, op UInt8, call_node, c_type_arg UInt32, args &List[UInt32],
	span Span
) Void {
	if op == C_OP_SIZE or op == C_OP_ALIGN {
		if (
			c_type_arg != 0 and c_type_arg != TY_ERROR
			and not is_c_pointee(cx, c_type_arg)
		) {
			name := if op == C_OP_SIZE { "c_size" } else { "c_align" }
			cx.report(
				span,
				"MS3000",
				f"`{name}` needs a C value or C struct, not {type_show(cx.hir, c_type_arg)}",
			)
		}

		return
	}

	if op == C_OP_CFN {
		check_c_fn_target(cx, args, span)
		return
	}

	is_ptr_to := op == C_OP_POINTER_TO or op == C_OP_CONST_POINTER_TO
	is_bytes := op == C_OP_BYTES_PTR
	is_list := op == C_OP_LIST_PTR
	if not is_ptr_to and not is_bytes and not is_list { return }

	name := if op == C_OP_POINTER_TO {
		"pointer_to"
	} else if op == C_OP_CONST_POINTER_TO {
		"const_pointer_to"
	} else if op == C_OP_BYTES_PTR {
		"bytes_ptr"
	} else {
		"list_ptr"
	}
	if call_node != cx.c_ptr_arg {
		cx.report(
			span.clone(),
			"MS3000",
			f"`{name}` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps",
		)
	}

	if is_ptr_to and not args.is_empty() {
		aty := cx.hir.ty(args[0])
		if aty != TY_ERROR and not is_c_pointee(cx, aty) {
			cx.report(
				span.clone(), "MS3000",
				f"`{name}` needs a C value or C struct, not {type_show(cx.hir, aty)}"
			)
		}
	}

	if is_list and not args.is_empty() {
		aty := cx.hir.ty(args[0])

		if is_list_ty(aty) {
			elem := cx.list_elem(aty)
			if (
				elem != TY_ERROR
				and (
					not is_c_value(cx, elem) or is_c_pointer(cx, elem)
					or has_non_null_nested_ptr(cx, elem)
				)
			) {
				cx.report(
					span,
					"MS3000",
					f"`list_ptr` needs a List of C values (sized number, Int, Float, Bool, or nullable Ptr/ConstPtr), not {type_show(cx.hir, elem)}",
				)
			}
		}
	}
}

// Reports a bodiless operation of @std/c.ms named as a value: it compiles to
// instructions, so it has no function to point at.
export fn report_c_value(var cx &Checker, name &String, span Span) Void {
	cx.report(
		span,
		"MS3000",
		f"`{name}` is an operation of @std/c.ms that compiles to machine instructions, not a function value; call it, or call it inside a closure",
	)
}

// Reports a C pointer (`Ptr[T]`/`ConstPtr[T]`, an `extern type` the program declares)
// named as a constructor: only C makes one.
export fn report_c_construct(var cx &Checker, name &String, span Span) Void {
	cx.report(
		span,
		"MS3000",
		f"{name} is a C pointer and has no constructor: an extern returns it, and null is a Ptr[T]?",
	)
}

// An `extern type` with fields: a C struct.
export fn is_c_struct(cx &Checker, ty UInt32) Bool {
	if not is_struct_ty(ty) { return false }

	sid := struct_idx(ty)
	return (
		sid >= 0 and sid < cx.hir.structs.length().to_int_wrapping()
		and cx.hir.structs[sid].is_c_struct
		and not cx.hir.structs[sid].field_types.is_empty()
	)
}

// Whether C struct `ty` holds a struct `target` by value through its fields at any
// depth. A cycle that misses `target` belongs to another struct, which reports it.
fn c_struct_holds(cx &Checker, ty UInt32, target Int, within &List[Int]) Bool {
	if not is_c_struct(cx, ty) { return false }

	sid := struct_idx(ty)
	if sid == target { return true }
	if within.contains(sid) { return false }

	var deeper = within.clone()
	deeper.append(sid)
	for field in cx.hir.structs[sid].field_types {
		if c_struct_holds(cx, field, target, deeper) { return true }
	}
	return false
}

// Where field `index` of the type declared by `decl` starts.
fn field_span(ast &Ast, decl UInt32, index Int, file UInt32) Span {
	ex := ast.rhs(decl).to_int()
	count := ast.extra[ex + 1].to_int()
	start := ast.extra[ex + 2 + count * 3 + index]
	name := ast.strings.get(ast.extra[ex + 2 + index * 3])
	return Span(file, start, start + (name.length().to_uint32() or 0))
}

// Whether `ty` is a fixed-size C inline array `[N]T`.
export fn is_c_array(cx &Checker, ty UInt32) Bool {
	if not is_struct_ty(ty) { return false }

	sid := struct_idx(ty)
	return (
		sid >= 0 and sid < cx.hir.structs.length().to_int_wrapping()
		and cx.hir.structs[sid].c_array_len > 0
	)
}

// Every field of a C struct the program declares is a C value or a C struct, and
// no C struct holds itself. Pointer fields must be nullable (`Ptr[T]?`/`ConstPtr[T]?`).
export fn check_c_structs(var cx &Checker, graph &ProjectGraph) Void {
	for sid in 0..cx.struct_decl_nodes.length().to_int_wrapping() {
		mi := cx.struct_mod_ids[sid]

		// `extern type X {}` declares no field: it is not a C struct, as for the C compiler.
		if (
			cx.hir.structs[sid].is_c_struct
			and cx.hir.structs[sid].field_types.is_empty()
		) {
			cx.hir.structs[sid].is_c_struct = false
			continue
		}

		if mi < 0 or not cx.hir.structs[sid].is_c_struct or graph.modules[mi].is_stdlib {
			continue
		}

		st := cx.hir.structs[sid].clone()
		ast := graph.modules[mi].ast
		decl := cx.struct_decl_nodes[sid]
		file := ast.span(decl).file
		name := ast.strings.get(ast.lhs(decl)).clone()

		for fi in 0..st.field_types.length().to_int_wrapping() {
			ft := st.field_types[fi]
			var checked_ft = ft
			while is_c_array(cx, checked_ft) {
				checked_ft = cx.hir.structs[struct_idx(checked_ft)].c_array_elem
			}

			fname := st.field_names[fi].clone()

			if fi < st.field_borrows.length().to_int_wrapping() and st.field_borrows[fi] {
				cx.report(
					field_span(ast, decl, fi, file),
					"MS3000",
					f"field {fname} of C struct {name} borrows its value, which C cannot hold; store the value by copy or through a Ptr",
				)
			} else if is_c_struct(cx, ft) and c_struct_holds(cx, ft, sid, []) {
				cx.report(
					field_span(ast, decl, fi, file),
					"MS3000",
					f"C struct {name} holds itself through field {fname}, so it would be infinitely large; hold the other struct through a Ptr",
				)
			} else if is_c_pointer(cx, checked_ft) {
				cx.report(
					field_span(ast, decl, fi, file),
					"MS3000",
					f"field {fname} of C struct {name} has non-null pointer type {type_show(cx.hir, checked_ft)}; zero-initialized C structs hold null, so write {type_show(cx.hir, checked_ft)}?",
				)
			} else if has_non_null_nested_ptr(cx, checked_ft) {
				cx.report(
					field_span(ast, decl, fi, file), "MS3000",
					nested_ptr_message(cx, checked_ft)
				)
			} else if (
				checked_ft != TY_ERROR and not is_c_value(cx, checked_ft)
				and not is_c_struct(cx, checked_ft)
			) {
				cx.report(
					field_span(ast, decl, fi, file),
					"MS3000",
					f"field {fname} of C struct {name} has type {type_show(cx.hir, checked_ft)}, which C cannot hold; a C struct's fields are sized numbers, Int, Float, Bool, Ptr and other C structs (extern types with fields)",
				)
			}
		}
	}
}

// The largest C struct that crosses by value. Up to 16 bytes every supported C ABI
// passes a struct in registers or by the address of a copy; a bigger one needs
// conventions (arm64's x8 result pointer, stack copies) that the back ends would have
// to grow, so it goes through a Ptr.
MAX_C_STRUCT_BYTES Int := 16

fn c_scalar_bytes(ty UInt32) Int {
	if ty == TY_BOOL or ty == TY_INT8 or ty == TY_UINT8 { return 1 }
	if ty == TY_INT16 or ty == TY_UINT16 { return 2 }
	if ty == TY_INT32 or ty == TY_UINT32 or ty == TY_FLOAT32 { return 4 }

	return 8
}

// The C size of C value or C struct `ty` (`align` receives its alignment): each
// field at its natural alignment in declaration order. Returns null when a nested
// C struct is cyclic or holds a non-C field (already reported by `check_c_structs`).
fn c_size_into(cx &Checker, ty UInt32, var align &Int, within &List[Int]) Int? {
	if not is_c_struct(cx, ty) {
		if not is_c_value(cx, ty) { return null }

		bytes := c_scalar_bytes(ty)
		align = bytes
		return bytes
	}

	sid := struct_idx(ty)
	if within.contains(sid) { return null }

	var deeper = within.clone()
	deeper.append(sid)

	st := cx.hir.structs[sid]

	if st.c_array_len > 0 {
		var elem_align = 1
		elem_bytes := c_size_into(cx, st.c_array_elem, elem_align, deeper)
		if elem_bytes == null { return null }

		align = elem_align
		return elem_bytes * st.c_array_len.to_int()
	}

	var size = 0
	align = 1

	for field in cx.hir.structs[sid].field_types {
		var field_align = 1
		bytes := c_size_into(cx, field, field_align, deeper)
		if bytes == null { return null }

		if st.is_c_union {
			if bytes > size { size = bytes }
			if field_align > align { align = field_align }
		} else if st.is_c_packed {
			size += bytes
		} else {
			size = (size + field_align - 1) / field_align * field_align + bytes
			if field_align > align { align = field_align }
		}
	}

	return if st.is_c_packed { size } else { (size + align - 1) / align * align }
}

// If `ty` is `CErrno[T]` or `CLastError[T]` from `@std/c.ms`, returns `T`, else
// `TY_ERROR`.
export fn c_errno_inner(cx &Checker, ty UInt32) UInt32 {
	if not is_struct_ty(ty) { return TY_ERROR }

	st := cx.hir.structs[struct_idx(ty)]
	if st.type_args.length() != 1 { return TY_ERROR }
	if (
		st.name.ends_with("__CErrno") or st.name.ends_with("__CLastError")
		or st.name.contains("__CErrno[") or st.name.contains("__CLastError[")
	) {
		return st.type_args[0]
	}

	return TY_ERROR
}

// Reports C struct `ty` passed or returned by value by extern `name` (`what`: its
// "passes parameter p as" or "returns") when it is over MAX_C_STRUCT_BYTES.
export fn check_c_struct_bytes(
	var cx &Checker, name, what &String, ty UInt32, span Span
) Void {
	if not is_c_struct(cx, ty) { return }

	var align = 1
	bytes := c_size_into(cx, ty, align, [])
	if bytes == null or bytes <= MAX_C_STRUCT_BYTES { return }

	shown := type_show(cx.hir, ty)
	cx.report(
		span,
		"MS3000",
		f"extern fn {name} {what} C struct {shown} by value, but it is {bytes} bytes; a C struct crosses by value only up to {MAX_C_STRUCT_BYTES} bytes, and a bigger one goes through a Ptr[{shown}]",
	)
}

// The type C gives a literal written through `...`: `int` for an integer, `double` for
// a fraction, TY_ERROR for any other expression.
export fn variadic_literal_type(ast &Ast, node UInt32) UInt32 {
	if node == AST_NONE { return TY_ERROR }
	if ast.tag(node) == NK_FLOAT_LIT { return TY_FLOAT64 }

	signed := (
		ast.tag(node) == NK_UNARY
		and (ast.lhs(node) == UOP_NEG or ast.lhs(node) == UOP_POS)
	)
	if signed { return variadic_literal_type(ast, ast.rhs(node)) }
	if eval_const_int(ast, node) != null { return TY_INT32 }

	return TY_ERROR
}

// A type C passes through `...`: 32- and 64-bit integers, `Float64`, or a C pointer.
export fn is_c_variadic_type(cx &Checker, ty UInt32) Bool {
	return (
		ty == TY_INT or ty == TY_INT32 or ty == TY_UINT32 or ty == TY_UINT64
		or ty == TY_FLOAT64 or is_c_pointer(cx, ty) or is_nullable_c_pointer(cx, ty)
	)
}
