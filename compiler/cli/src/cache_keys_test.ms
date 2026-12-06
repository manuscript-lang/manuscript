// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// Unit tests for canonical order-independent per-CGU cache keys in `ms1`.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	build_cgu_key_index,
	cranelift_cgu_key,
	cranelift_cgu_key_indexed,
	cranelift_common_key,
	llvm_object_key,
	llvm_object_key_with_id,
	resolve_lib_identity,
	tables_set_key,
	tables_set_key_with_id from "./cache_keys.ms",
	build_cgu_plan from "@mir/cgu.ms",
	MIR_TY_INT,
	MOP_ADD_CHK,
	MOP_CALL,
	MOP_ICONST,
	MOP_LOCAL_LOAD,
	MOP_RET,
	MirModule,
	mir_func_new from "@mir/mir.ms",
	Span from "@syntax/span.ms",
)

fn build_two_file_mir(swap Bool, a_delta, b_val Int) MirModule {
	fa_idx := if swap { 1 } else { 0 }
	fb_idx := if swap { 0 } else { 1 }
	files := if swap { ["src/b.ms", "src/a.ms"] } else { ["src/a.ms", "src/b.ms"] }
	var fa = mir_func_new(f"m{fa_idx}__helper", false, 1, [MIR_TY_INT], MIR_TY_INT)
	fa.span = Span(file: fa_idx.to_uint32() or 0, start: 0, end: 10)

	abb := fa.new_block()
	p0 := fa.emit(abb, MOP_LOCAL_LOAD, MIR_TY_INT, 0, 0, fa.span.clone())
	c1 := fa.emit(abb, MOP_ICONST, MIR_TY_INT, fa.add_int(a_delta), 0, fa.span.clone())
	sum := fa.emit(abb, MOP_ADD_CHK, MIR_TY_INT, p0, c1, fa.span.clone())
	fa.terminate(abb, MOP_RET, sum, 0, fa.span.clone())

	var fb = mir_func_new(f"m{fb_idx}__entry_b", false, 0, [], MIR_TY_INT)
	fb.span = Span(file: fb_idx.to_uint32() or 0, start: 0, end: 10)

	bbb := fb.new_block()
	bv := fb.emit(bbb, MOP_ICONST, MIR_TY_INT, fb.add_int(b_val), 0, fb.span.clone())
	ex := fb.push_extra(1)
	_ea := fb.push_extra(bv)
	callee_idx := if swap { 1 } else { 0 }
	res := fb.emit(
		bbb,
		MOP_CALL,
		MIR_TY_INT,
		callee_idx.to_uint32() or 0,
		ex,
		fb.span.clone(),
	)
	fb.terminate(bbb, MOP_RET, res, 0, fb.span.clone())

	var fm = mir_func_new("main", false, 0, [], MIR_TY_INT)
	fm.span = Span(file: fb_idx.to_uint32() or 0, start: 12, end: 20)

	mbb := fm.new_block()
	mex := fm.push_extra(0)
	b_idx := if swap { 0 } else { 1 }
	mv := fm.emit(
		mbb,
		MOP_CALL,
		MIR_TY_INT,
		b_idx.to_uint32() or 0,
		mex,
		fm.span.clone(),
	)
	fm.terminate(mbb, MOP_RET, mv, 0, fm.span.clone())

	funcs := if swap { [fb, fa, fm] } else { [fa, fb, fm] }
	return MirModule(
		funcs: funcs,
		uses_runtime: true,
		source_files: files,
		source_line_starts: [[0, 12], [0, 12]],
	)
}

test "cranelift_cgu_key is invariant under unrelated file edits and module reordering" {
	m1 := build_two_file_mir(false, 1, 41)
	p1 := build_cgu_plan(m1, true)
	m2 := build_two_file_mir(true, 1, 99)
	p2 := build_cgu_plan(m2, true)
	m3 := build_two_file_mir(false, 2, 41)
	p3 := build_cgu_plan(m3, true)
	ka1 := cranelift_cgu_key(
		"cid",
		"/nonexistent/cl.so",
		"x86_64-unknown-linux-gnu",
		m1,
		p1,
		p1.cgus[1],
		"/work",
		m1.source_files,
		[],
	)
	ka2 := cranelift_cgu_key(
		"cid",
		"/nonexistent/cl.so",
		"x86_64-unknown-linux-gnu",
		m2,
		p2,
		p2.cgus[1],
		"/work",
		m2.source_files,
		[],
	)
	ka3 := cranelift_cgu_key(
		"cid",
		"/nonexistent/cl.so",
		"x86_64-unknown-linux-gnu",
		m3,
		p3,
		p3.cgus[1],
		"/work",
		m3.source_files,
		[],
	)
	expect_equal(p1.cgus[1].name, "src/a.ms")?
	expect_equal(p2.cgus[1].name, "src/a.ms")?
	expect_equal(ka1, ka2)?
	expect_true(ka1 != ka3)?

	// Changing only a function body in `src/b.ms` (same module order) hits
	// `__ms_common`.
	m4 := build_two_file_mir(false, 1, 99)
	p4 := build_cgu_plan(m4, true)
	kc1 := cranelift_common_key(
		"cid",
		"/nonexistent/cl.so",
		"x86_64-unknown-linux-gnu",
		m1,
		p1,
	)
	kc4 := cranelift_common_key(
		"cid",
		"/nonexistent/cl.so",
		"x86_64-unknown-linux-gnu",
		m4,
		p4,
	)
	expect_equal(kc1, kc4)?

	ts1 := tables_set_key(
		"cid",
		"/nonexistent/cl.so",
		"x86_64-unknown-linux-gnu",
		"cl",
		["a", "b"],
	)
	ts2 := tables_set_key(
		"cid",
		"/nonexistent/cl.so",
		"x86_64-unknown-linux-gnu",
		"cl",
		["a", "c"],
	)
	expect_true(ts1 != ts2)?
}

test "indexed and pre-resolved cache keys match baseline keys exactly" {
	m1 := build_two_file_mir(false, 1, 41)
	p1 := build_cgu_plan(m1, true)
	lib_path := "/nonexistent/cl.so"
	lib_id := resolve_lib_identity(lib_path)
	var idx = build_cgu_key_index(m1, p1, lib_id)

	for ci in 1..p1.cgus.length() {
		direct := cranelift_cgu_key(
			"cid",
			lib_path,
			"x86_64-unknown-linux-gnu",
			m1,
			p1,
			p1.cgus[ci],
			"/work",
			m1.source_files,
			[],
		)
		indexed := cranelift_cgu_key_indexed(
			idx,
			"cid",
			"x86_64-unknown-linux-gnu",
			m1,
			p1,
			p1.cgus[ci],
			"/work",
			m1.source_files,
			[],
		)
		expect_equal(indexed, direct)?
	}

	expect_equal(
		llvm_object_key_with_id(
			"cid",
			lib_id,
			"x86_64-unknown-linux-gnu",
			"default<O2>",
			2,
			"; ir",
		),
		llvm_object_key(
			"cid",
			lib_path,
			"x86_64-unknown-linux-gnu",
			"default<O2>",
			2,
			"; ir",
		),
	)?
	expect_equal(
		tables_set_key_with_id(
			"cid",
			lib_id,
			"x86_64-unknown-linux-gnu",
			"cl",
			["a", "b"],
		),
		tables_set_key(
			"cid",
			lib_path,
			"x86_64-unknown-linux-gnu",
			"cl",
			["a", "b"],
		),
	)?
}
