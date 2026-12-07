// Unit tests for Cranelift fault-table (`MsTables`) encoding.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	build_tables_blob, include_in_fault_tables from "./cl_tables.ms",
	MIR_TY_VOID, MirModule, MirScope, mir_func_new from "@mir/mir.ms",
)

TABLE_HEADER Int := 80
TABLE_FUNC Int := 24
TABLE_LINE Int := 16
TABLE_SCOPE Int := 16
NO_FILE_U32 UInt32 := 4294967295
NO_FILE_INT Int := 4294967295

fn read_u32(blob List[UInt8], at Int) Int {
	var out = 0
	var shift = 1

	for k in 0..4 {
		out += blob[at + k].to_int() * shift
		shift *= 256
	}

	return out
}

test "cl_tables emits line 0 for synthetic ranges and exact lines for known spans" {
	// Source file with lines starting at offsets 0, 10, 20, 30, 40, 50, 60 (lines
	// 1..7). Function `forever.grow` has `f.span` on line 7 (offset 62), matching how
	// `depth.ms` clones `f.span` onto synthetic `.grow` shims while leaving every
	// instruction at
	// `span_none()`.
	var shim = mir_func_new("forever.grow", false, 0, [], MIR_TY_VOID)
	shim.span.file = 0
	shim.span.start = 62
	shim.span.end = 70

	_b0 := shim.new_block()
	var user = mir_func_new("forever", false, 0, [], MIR_TY_VOID)
	user.span.file = 0
	user.span.start = 42
	user.span.end = 50

	_b1 := user.new_block()
	mod := MirModule(
		funcs: [shim, user],
		source_files: ["test.ms"],
		source_line_starts: [[0, 10, 20, 30, 40, 50, 60]],
	)

	// Ranges:
	// - `forever.grow`: single synthetic range with `file == NO_FILE_U32` (`known == false`).
	// - `forever`: first range synthetic (`known == false`), second range at file 0, line 6.
	ranges List[List[UInt32]] := [
		[0, 32, NO_FILE_U32, 0, 0],
		[0, 16, NO_FILE_U32, 0, 0, 16, 48, 0, 6, 1],
	]
	built := build_tables_blob(mod, [0, 1], [10, 11], 99, [32, 48], ranges)
	funcs_at := TABLE_HEADER
	lines_at := funcs_at + 2 * TABLE_FUNC

	// Function entries retain their declaration line (7 for `forever.grow`, 5 for
	// `forever`).
	expect_equal(read_u32(built.blob, funcs_at + 20), 7)?
	expect_equal(read_u32(built.blob, funcs_at + TABLE_FUNC + 20), 5)?

	// Line entry 0 (`forever.grow` synthetic range): line == 0, file == NO_FILE.
	expect_equal(read_u32(built.blob, lines_at + 8), 0)?
	expect_equal(read_u32(built.blob, lines_at + 12), NO_FILE_INT)?

	// Line entry 1 (`forever` synthetic prologue range): line == 0, file == NO_FILE.
	expect_equal(read_u32(built.blob, lines_at + TABLE_LINE + 8), 0)?
	expect_equal(read_u32(built.blob, lines_at + TABLE_LINE + 12), NO_FILE_INT)?

	// Line entry 2 (`forever` real source range): line == 6, file == 0 (first interned
	// path).
	expect_equal(read_u32(built.blob, lines_at + 2 * TABLE_LINE + 8), 6)?
	expect_equal(read_u32(built.blob, lines_at + 2 * TABLE_LINE + 12), 0)?
}

test "cl_tables emits ABI 3 MsScopeEntry and line_scopes for nested inlined scopes" {
	var caller = mir_func_new("main", false, 0, [], MIR_TY_VOID)
	caller.span.file = 0
	caller.span.start = 52
	caller.span.end = 58

	var call_mid = caller.span.clone()
	var call_add = caller.span.clone()
	call_add.start = 22
	call_add.end = 28
	caller.scopes = [MirScope("mid", 0, 0, call_mid), MirScope("add", 0, 1, call_add)]

	_b0 := caller.new_block()
	mod := MirModule(
		funcs: [caller],
		source_files: ["demo.ms"],
		source_line_starts: [[0, 10, 20, 30, 40, 50, 60]],
	)

	// Three ranges in `main`: body (scope 0), `mid` (scope 1), and nested `add` (scope
	// 2).
	ranges List[List[UInt32]] := [[0, 12, 0, 6, 0, 12, 24, 0, 3, 1, 24, 36, 0, 1, 2]]
	built := build_tables_blob(mod, [0], [10], 99, [36], ranges)

	// Header: ABI 3, 1 func, 3 lines, 2 scopes.
	expect_equal(read_u32(built.blob, 0), 3)?
	expect_equal(read_u32(built.blob, 16), 1)?
	expect_equal(read_u32(built.blob, 32), 3)?
	expect_equal(read_u32(built.blob, 72), 2)?

	lscopes_at := TABLE_HEADER + TABLE_FUNC + 3 * TABLE_LINE
	scopes_at := lscopes_at + 3 * 4

	// line_scopes maps each range to 0, 1, 2.
	expect_equal(read_u32(built.blob, lscopes_at), 0)?
	expect_equal(read_u32(built.blob, lscopes_at + 4), 1)?
	expect_equal(read_u32(built.blob, lscopes_at + 8), 2)?

	// Scope 1 (`mid`): parent 0, call_line 6 (offset 52).
	expect_equal(read_u32(built.blob, scopes_at + 8), 0)?
	expect_equal(read_u32(built.blob, scopes_at + 12), 6)?

	// Scope 2 (`add`): parent 1, call_line 3 (offset 22).
	expect_equal(read_u32(built.blob, scopes_at + TABLE_SCOPE + 8), 1)?
	expect_equal(read_u32(built.blob, scopes_at + TABLE_SCOPE + 12), 3)?
}

test "include_in_fault_tables excludes adapters, stack-check stubs, externs, and empty funcs" {
	var normal = mir_func_new("m0__Item__run", false, 0, [], MIR_TY_VOID)
	_nb := normal.new_block()
	expect_true(include_in_fault_tables(normal))?

	var body = mir_func_new("m0__fat.body", false, 0, [], MIR_TY_VOID)
	_bb := body.new_block()
	expect_true(include_in_fault_tables(body))?

	var fnref = mir_func_new("__fnref_m0__crash", false, 0, [], MIR_TY_VOID)
	_fb := fnref.new_block()
	expect_true(not include_in_fault_tables(fnref))?

	var bm = mir_func_new("__bm_977", false, 0, [], MIR_TY_VOID)
	_bmb := bm.new_block()
	expect_true(not include_in_fault_tables(bm))?

	var stub = mir_func_new("m0__fat", false, 0, [], MIR_TY_VOID)
	_sb := stub.new_block()
	stub.tail_callee = 1
	expect_true(include_in_fault_tables(stub))?

	var ext = mir_func_new("msrt_abort", false, 0, [], MIR_TY_VOID)
	ext.is_extern = true

	_eb := ext.new_block()
	expect_true(not include_in_fault_tables(ext))?

	empty := mir_func_new("m0__decl_only", false, 0, [], MIR_TY_VOID)
	expect_true(not include_in_fault_tables(empty))?
}
