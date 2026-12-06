import (
	Checker from "./check_state.ms",
	type_show from "./type_show.ms",
	TY_BOOL,
	TY_FLOAT32,
	TY_INT16,
	TY_INT32,
	TY_INT8,
	TY_UINT16,
	TY_UINT32,
	TY_UINT8,
	is_numeric_type,
	is_struct_ty,
	struct_idx from "./types.ms",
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

// An `extern type` with fields: a C struct.
export fn is_c_struct(cx Checker, ty UInt32) Bool {
	if not is_struct_ty(ty) { return false }

	sid := struct_idx(ty)
	return (
		sid >= 0
		and sid < cx.hir.structs.length()
		and cx.hir.structs[sid].is_c_struct
	)
}

// Whether C struct `ty` holds a struct `target` by value through its fields at any
// depth. A cycle that misses `target` belongs to another struct, which reports it.
fn c_struct_holds(cx Checker, ty UInt32, target Int, within List[Int]) Bool {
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
fn field_span(ast Ast, decl UInt32, index Int, file UInt32) Span {
	ex := ast.rhs(decl).to_int()
	count := ast.extra[ex + 1].to_int()
	start := ast.extra[ex + 2 + count * 3 + index]
	name := ast.strings.get(ast.extra[ex + 2 + index * 3])
	return Span(file, start, start + (name.length().to_uint32() or 0))
}

// Every field of a C struct the program declares is a C value or a C struct, and
// no C struct holds itself.
export fn check_c_structs(var cx Checker, graph ProjectGraph) Void {
	for sid in 0..cx.struct_decl_nodes.length() {
		mi := cx.struct_mod_ids[sid]

		// `extern type X {}` declares no field: it is not a C struct, as for the C compiler.
		if (
			cx.hir.structs[sid].is_c_struct
			and cx.hir.structs[sid].field_types.is_empty()
		) {
			cx.hir.structs[sid].is_c_struct = false
			continue
		}

		if mi < 0 or not cx.hir.structs[sid].is_c_struct or graph.modules[mi].is_stdlib { continue }

		st := cx.hir.structs[sid].clone()
		ast := graph.modules[mi].ast
		decl := cx.struct_decl_nodes[sid]
		file := ast.span(decl).file
		name := ast.strings.get(ast.lhs(decl)).clone()

		for fi in 0..st.field_types.length() {
			ft := st.field_types[fi]
			fname := st.field_names[fi].clone()

			if fi < st.field_borrows.length() and st.field_borrows[fi] {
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
			} else if not is_c_value(cx, ft) and not is_c_struct(cx, ft) {
				cx.report(
					field_span(ast, decl, fi, file),
					"MS3000",
					f"field {fname} of C struct {name} has type {type_show(cx.hir, ft)}, which C cannot hold; a C struct's fields are sized numbers, Int, Float, Bool, Ptr and other C structs (extern types with fields)",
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
fn c_size_into(cx Checker, ty UInt32, var align Int, within List[Int]) Int? {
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

	var size = 0
	align = 1

	for field in cx.hir.structs[sid].field_types {
		var field_align = 1
		bytes := c_size_into(cx, field, field_align, deeper)
		if bytes == null { return null }

		size = (size + field_align - 1) / field_align * field_align + bytes
		if field_align > align { align = field_align }
	}

	return (size + align - 1) / align * align
}

// Reports C struct `ty` passed or returned by value by extern `name` (`what`: its
// "passes parameter p as" or "returns") when it is over MAX_C_STRUCT_BYTES.
export fn check_c_struct_bytes(
	var cx Checker,
	name,
	what String,
	ty UInt32,
	move span Span,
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
