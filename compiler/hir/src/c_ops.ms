import (
	Checker from "./check_state.ms",
	type_show from "./type_show.ms",
	TY_BOOL, is_numeric_type, is_struct_ty, struct_idx from "./types.ms",
	Ast, NK_BLOCK from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
	Span from "@syntax/span.ms",
)

// The operations of @std/c.ms that the compiler writes itself. Each is a bodiless
// declaration (`fn Ptr[T].read() T { ... }`) that the checker binds to the symbol
// `ms_c_<receiver>_<name>`; lowering replaces every call of it with MIR instructions,
// so no such symbol is ever linked.
export C_OP_NONE UInt8 := 0
export C_OP_NULL UInt8 := 1
export C_OP_IS_NULL UInt8 := 2
export C_OP_ADDRESS UInt8 := 3
export C_OP_EQUALS UInt8 := 4
export C_OP_AT UInt8 := 5
export C_OP_READ UInt8 := 6
export C_OP_WRITE UInt8 := 7

// The operation a bodiless declaration of @std/c.ms stands for, by its symbol, or
// `C_OP_NONE`.
export fn c_op_of(name String) UInt8 {
	if name == "ms_c_null_ptr" { return C_OP_NULL }
	if name == "ms_c_ptr_is_null" { return C_OP_IS_NULL }
	if name == "ms_c_ptr_address" { return C_OP_ADDRESS }
	if name == "ms_c_ptr_equals" { return C_OP_EQUALS }
	if name == "ms_c_ptr_at" { return C_OP_AT }
	if name == "ms_c_ptr_read" { return C_OP_READ }
	if name == "ms_c_ptr_write" { return C_OP_WRITE }

	return C_OP_NONE
}

// Whether module `mi` is @std/c.ms, the one module whose bodiless operations and
// extern types are C's own.
export fn is_c_module(graph ProjectGraph, mi Int) Bool {
	if mi < 0 or mi >= graph.modules.length() or not graph.modules[mi].is_stdlib { return false }

	path := graph.modules[mi].path
	return path == f"{graph.stdlib_root}/c.ms" or path == f"{graph.stdlib_root}\\c.ms"
}

// A bodiless declaration's `{ ... }`.
export fn is_stub_body(ast Ast, body UInt32) Bool {
	return ast.tag(body) == NK_BLOCK and ast.rhs(body) == 0
}

// Whether the operation reads, writes or steps over the pointed-at value, so the
// value must be one C holds in memory.
export fn c_op_needs_value(op UInt8) Bool {
	return op == C_OP_AT or op == C_OP_READ or op == C_OP_WRITE
}

// A `Ptr[T]` of @std/c.ms: a C pointer that copies like a number.
export fn is_c_pointer(cx Checker, ty UInt32) Bool {
	if not is_struct_ty(ty) { return false }

	sid := struct_idx(ty)
	if sid < 0 or sid >= cx.hir.structs.length() { return false }

	return cx.hir.structs[sid].is_c_ptr
}

// A value C holds in memory: a sized number, `Int`, `Float`, `Bool` or a `Ptr`.
export fn is_c_value(cx Checker, ty UInt32) Bool {
	return is_numeric_type(ty) or ty == TY_BOOL or is_c_pointer(cx, ty)
}

// Reports a `Ptr[T]` read, write or step (`at`) whose `T` C does not hold in memory.
export fn check_c_op_value(var cx Checker, op UInt8, rty UInt32, move span Span) Void {
	if not c_op_needs_value(op) or not is_c_pointer(cx, rty) { return }

	args := cx.hir.structs[struct_idx(rty)].type_args
	if args.is_empty() or is_c_value(cx, args[0]) { return }

	name := if op == C_OP_AT { "at" } else if op == C_OP_READ { "read" } else { "write" }
	cx.report(
		span,
		"MS3000",
		f"Ptr.{name} needs a pointer to a value C holds in memory (a sized number, Int, Float, Bool or Ptr), but {type_show(cx.hir, rty)} points at {type_show(cx.hir, args[0])}",
	)
}

// Reports a bodiless operation of @std/c.ms named as a value: it compiles to
// instructions, so it has no function to point at.
export fn report_c_value(var cx Checker, name String, move span Span) Void {
	cx.report(
		span,
		"MS3000",
		f"`{name}` is an operation of @std/c.ms that compiles to machine instructions, not a function value; call it, or call it inside a closure",
	)
}

// Reports a C pointer (`Ptr[T]`, an `extern type` the program declares) named as a
// constructor: only C makes one.
export fn report_c_construct(var cx Checker, name String, move span Span) Void {
	cx.report(
		span,
		"MS3000",
		f"{name} is a C pointer and has no constructor: an extern returns it, and null_ptr[T]() is the null Ptr",
	)
}
