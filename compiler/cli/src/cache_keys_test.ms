// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// Unit tests for canonical order-independent per-CGU cache keys in `ms1`.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	build_cgu_key_index,
	cranelift_cgu_key,
	cranelift_cgu_key_indexed,
	cranelift_common_key,
	cranelift_object_key,
	decode_link_manifest,
	encode_link_manifest,
	link_manifest_key,
	llvm_cgu_key,
	llvm_cgu_key_indexed,
	llvm_common_key,
	llvm_common_key_indexed,
	llvm_object_key,
	llvm_object_key_with_id,
	resolve_lib_identity,
	tables_set_key,
	tables_set_key_with_id from "./cache_keys.ms",
	emit_llvm_common_cgu_ir, prepare_llvm_cgu_shared from "@emit/emit_llvm.ms",
	MirCguPlan, build_cgu_plan from "@mir/cgu.ms",
	MIR_TY_BOOL,
	MIR_TY_INT,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MOP_ADD_CHK,
	MOP_CALL,
	MOP_ICONST,
	MOP_IFACE_BOX,
	MOP_IFACE_IS,
	MOP_LOCAL_LOAD,
	MOP_RET,
	MirModule,
	MirStruct,
	mir_func_new from "@mir/mir.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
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

fn key_with_sources(
	m MirModule,
	plan MirCguPlan,
	cgu Int,
	sources List[String],
) String {
	return cranelift_cgu_key(
		"cid",
		"/nonexistent/cl.so",
		"x86_64-unknown-linux-gnu",
		m,
		plan,
		plan.cgus[cgu],
		"/work",
		m.source_files,
		sources,
	)
}

// A span reaches object code only as a line, so text that moves no line a CGU's code
// sits on (a trailing comment, a longer line) must not change its key; a line shift
// must.
test "cranelift_cgu_key follows the lines of a CGU's spans, not its file text" {
	m := build_two_file_mir(false, 1, 41)
	plan := build_cgu_plan(m, true)
	expect_equal(plan.cgus[2].name, "src/b.ms")?

	base := "aaaaaaaaaaa\nbbbbbbbb\n"
	trailing := f"{base}// a comment\n"
	longer := "aaaaaaaaaaa\nbbbbbbbbbbbbbbbbbbbb\n"
	shifted := f"// 1\n// 2\n// 3\n{base}"
	k_base := key_with_sources(m, plan, 2, [base.clone(), base.clone()])
	k_trailing := key_with_sources(m, plan, 2, [trailing.clone(), trailing.clone()])
	k_longer := key_with_sources(m, plan, 2, [longer.clone(), longer.clone()])
	k_shifted := key_with_sources(m, plan, 2, [shifted.clone(), shifted.clone()])
	expect_equal(k_base, k_trailing)?
	expect_equal(k_base, k_longer)?
	expect_true(k_base != k_shifted)?
}

fn object_key_with_sources(m MirModule, sources List[String]) String {
	return cranelift_object_key(
		"cid",
		"/nonexistent/cl.so",
		"x86_64-unknown-linux-gnu",
		m,
		"/work",
		m.source_files,
		sources,
	)
}

test "cranelift_object_key follows the lines of the module's spans, not its file text" {
	m := build_two_file_mir(false, 1, 41)
	base := "aaaaaaaaaaa\nbbbbbbbb\n"
	trailing := f"{base}// a comment\n"
	shifted := f"// 1\n// 2\n// 3\n{base}"
	k_base := object_key_with_sources(m, [base.clone(), base.clone()])
	k_trailing := object_key_with_sources(m, [trailing.clone(), trailing.clone()])
	k_shifted := object_key_with_sources(m, [shifted.clone(), shifted.clone()])
	expect_equal(k_base, k_trailing)?
	expect_true(k_base != k_shifted)?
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

test "encode_link_manifest and decode_link_manifest validate strictly" {
	k1 := "0123456789abcdef0123456789abcdef"
	k2 := "fedcba9876543210fedcba9876543210"
	encoded := encode_link_manifest(true, [k1.clone(), k2.clone()])
	decoded := decode_link_manifest(encoded)
	expect_true(decoded != null)?

	if decoded != null {
		expect_true(decoded.uses_runtime)?
		expect_equal(decoded.obj_keys.length(), 2)?
		expect_equal(decoded.obj_keys[0], k1)?
		expect_equal(decoded.obj_keys[1], k2)?
	}

	// Windows CRLF line endings decode identically.
	crlf := f"MSLK1 0 1\r\n{k1}\r\n".to_bytes()
	decoded_crlf := decode_link_manifest(crlf)
	expect_true(decoded_crlf != null)?

	if decoded_crlf != null {
		expect_true(not decoded_crlf.uses_runtime)?
		expect_equal(decoded_crlf.obj_keys.length(), 1)?
		expect_equal(decoded_crlf.obj_keys[0], k1)?
	}

	// Corrupt/truncated/invalid payloads must degrade to null.
	expect_true(decode_link_manifest("".to_bytes()) == null)?
	expect_true(decode_link_manifest(f"MSLK1 1 1\n{k1}".to_bytes()) == null)?
	expect_true(decode_link_manifest("MSLK1 1 0\n".to_bytes()) == null)?
	expect_true(decode_link_manifest(f"MSLK2 1 1\n{k1}\n".to_bytes()) == null)?
	expect_true(decode_link_manifest(f"MSLK1 2 1\n{k1}\n".to_bytes()) == null)?
	expect_true(decode_link_manifest(f"MSLK1 1 2\n{k1}\n".to_bytes()) == null)?
	expect_true(decode_link_manifest(f"MSLK1 1 1\n{k1}\nextra\n".to_bytes()) == null)?
	expect_true(
		decode_link_manifest(
			f"MSLK1 1 9223372036854775807\n{k1}\n".to_bytes()
		) == null
	)?
	expect_true(decode_link_manifest(f"MSLK1 1 1\n{k1}\r\r\n".to_bytes()) == null)?
	expect_true(decode_link_manifest("MSLK1 1 1\nnothex\n".to_bytes()) == null)?
	expect_true(
		decode_link_manifest(
			"MSLK1 1 1\n0123456789ABCDEF0123456789ABCDEF\n".to_bytes()
		) == null
	)?
}

fn sample_project_graph(src, path, stdlib_root, intrinsic_src String) ProjectGraph {
	var spec_map = Map[String, UInt32]()
	spec_map["./b.ms"] = 1

	var std_map = Map[String, String]()
	std_map["core/intrinsics.ms"] = intrinsic_src.clone()

	m0 := Module(
		id: 0,
		path: path.clone(),
		source: src.clone(),
		ast: parse(0, src),
		deps: [1],
		spec_to_dep: spec_map,
		is_stdlib: false,
	)
	m1 := Module(
		id: 1,
		path: "/work/b.ms",
		source: "export fn b() Int => 1\n",
		ast: parse(1, "export fn b() Int => 1\n"),
		deps: [],
		spec_to_dep: Map[String, UInt32](),
		is_stdlib: false,
	)
	var p2i = Map[String, UInt32]()
	p2i[path.clone()] = 0
	p2i["/work/b.ms"] = 1
	return ProjectGraph(
		modules: [m0, m1],
		topo_order: [1, 0],
		path_to_id: p2i,
		diags: [],
		stdlib_root: stdlib_root.clone(),
		stdlib_sources: std_map,
	)
}

test "link_manifest_key is deterministic and changes on every sound input" {
	g0 := sample_project_graph("fn main() Void {}\n", "/work/main.ms", "/std", "v1")
	base := link_manifest_key(
		"cid1",
		"lib1",
		"x86_64-unknown-linux-gnu",
		"debug",
		false,
		true,
		true,
		false,
		g0,
	)
	same := link_manifest_key(
		"cid1",
		"lib1",
		"x86_64-unknown-linux-gnu",
		"debug",
		false,
		true,
		true,
		false,
		g0,
	)
	expect_equal(base, same)?
	expect_equal(base.length(), 32)?

	// Mode, backend, and env flags must all distinguish keys.
	expect_true(
		base != link_manifest_key(
			"cid1",
			"lib2",
			"x86_64-unknown-linux-gnu",
			"debug",
			false,
			true,
			true,
			false,
			g0,
		)
	)?
	expect_true(
		base != link_manifest_key(
			"cid1",
			"lib1",
			"x86_64-unknown-linux-gnu",
			"release",
			false,
			true,
			true,
			false,
			g0,
		)
	)?
	expect_true(
		base != link_manifest_key(
			"cid1",
			"lib1",
			"x86_64-unknown-linux-gnu",
			"debug",
			true,
			true,
			true,
			false,
			g0,
		)
	)?
	expect_true(
		base != link_manifest_key(
			"cid1",
			"lib1",
			"x86_64-unknown-linux-gnu",
			"debug",
			false,
			false,
			true,
			false,
			g0,
		)
	)?
	expect_true(
		base != link_manifest_key(
			"cid1",
			"lib1",
			"x86_64-unknown-linux-gnu",
			"debug",
			false,
			true,
			false,
			false,
			g0,
		)
	)?
	expect_true(
		base != link_manifest_key(
			"cid1",
			"lib1",
			"x86_64-unknown-linux-gnu",
			"debug",
			false,
			true,
			true,
			true,
			g0,
		)
	)?

	// Source text, module path, stdlib_root, and stdlib_sources must all distinguish
	// keys.
	g_src := sample_project_graph(
		"fn main() Void { _ := 1 }\n",
		"/work/main.ms",
		"/std",
		"v1",
	)
	g_path := sample_project_graph(
		"fn main() Void {}\n",
		"/other/main.ms",
		"/std",
		"v1",
	)
	g_stdroot := sample_project_graph(
		"fn main() Void {}\n",
		"/work/main.ms",
		"/std2",
		"v1",
	)
	g_stdsrc := sample_project_graph(
		"fn main() Void {}\n",
		"/work/main.ms",
		"/std",
		"v2",
	)
	expect_true(
		base != link_manifest_key(
			"cid1",
			"lib1",
			"x86_64-unknown-linux-gnu",
			"debug",
			false,
			true,
			true,
			false,
			g_src,
		)
	)?
	expect_true(
		base != link_manifest_key(
			"cid1",
			"lib1",
			"x86_64-unknown-linux-gnu",
			"debug",
			false,
			true,
			true,
			false,
			g_path,
		)
	)?
	expect_true(
		base != link_manifest_key(
			"cid1",
			"lib1",
			"x86_64-unknown-linux-gnu",
			"debug",
			false,
			true,
			true,
			false,
			g_stdroot,
		)
	)?
	expect_true(
		base != link_manifest_key(
			"cid1",
			"lib1",
			"x86_64-unknown-linux-gnu",
			"debug",
			false,
			true,
			true,
			false,
			g_stdsrc,
		)
	)?
}

test "llvm_cgu_key and llvm_common_key are order-independent and sound" {
	m1 := build_two_file_mir(false, 1, 41)
	p1 := build_cgu_plan(m1, true)
	m2 := build_two_file_mir(true, 1, 99)
	p2 := build_cgu_plan(m2, true)
	m3 := build_two_file_mir(false, 2, 41)
	p3 := build_cgu_plan(m3, true)
	lib_path := "/nonexistent/llvm.so"
	lib_id := resolve_lib_identity(lib_path)
	ka1 := llvm_cgu_key(
		"cid",
		lib_path,
		"x86_64-unknown-linux-gnu",
		"default<O3>",
		3,
		m1,
		p1,
		p1.cgus[1],
	)
	ka2 := llvm_cgu_key(
		"cid",
		lib_path,
		"x86_64-unknown-linux-gnu",
		"default<O3>",
		3,
		m2,
		p2,
		p2.cgus[1],
	)
	ka3 := llvm_cgu_key(
		"cid",
		lib_path,
		"x86_64-unknown-linux-gnu",
		"default<O3>",
		3,
		m3,
		p3,
		p3.cgus[1],
	)
	expect_equal(ka1, ka2)?
	expect_true(ka1 != ka3)?

	// Indexed helper matches direct helper exactly.
	var idx = build_cgu_key_index(m1, p1, lib_id)
	expect_equal(
		llvm_cgu_key_indexed(
			idx,
			"cid",
			lib_id,
			"x86_64-unknown-linux-gnu",
			"default<O3>",
			3,
			m1,
			p1,
			p1.cgus[1],
		),
		ka1,
	)?
	expect_equal(
		llvm_common_key_indexed(
			idx,
			"cid",
			lib_id,
			"x86_64-unknown-linux-gnu",
			"default<O3>",
			3,
			m1,
			p1,
		),
		llvm_common_key(
			"cid",
			lib_path,
			"x86_64-unknown-linux-gnu",
			"default<O3>",
			3,
			m1,
			p1,
		),
	)?

	// Pipeline, opt_level, c_abi, and tail_callee must all invalidate worker keys.
	expect_true(
		ka1 != llvm_cgu_key(
			"cid",
			lib_path,
			"x86_64-unknown-linux-gnu",
			"default<O2>",
			3,
			m1,
			p1,
			p1.cgus[1],
		)
	)?
	expect_true(
		ka1 != llvm_cgu_key(
			"cid",
			lib_path,
			"x86_64-unknown-linux-gnu",
			"default<O3>",
			2,
			m1,
			p1,
			p1.cgus[1],
		)
	)?

	var m_abi = build_two_file_mir(false, 1, 41)
	m_abi.c_abi = 1

	p_abi := build_cgu_plan(m_abi, true)
	expect_true(
		ka1 != llvm_cgu_key(
			"cid",
			lib_path,
			"x86_64-unknown-linux-gnu",
			"default<O3>",
			3,
			m_abi,
			p_abi,
			p_abi.cgus[1],
		)
	)?

	var m_tail = build_two_file_mir(false, 1, 41)
	m_tail.funcs[1].tail_callee = 0

	p_tail := build_cgu_plan(m_tail, true)
	kb1 := llvm_cgu_key(
		"cid",
		lib_path,
		"x86_64-unknown-linux-gnu",
		"default<O3>",
		3,
		m1,
		p1,
		p1.cgus[2],
	)
	kb_tail := llvm_cgu_key(
		"cid",
		lib_path,
		"x86_64-unknown-linux-gnu",
		"default<O3>",
		3,
		m_tail,
		p_tail,
		p_tail.cgus[2],
	)
	expect_true(kb1 != kb_tail)?

	// Pure body edits hit `__ms_common`; c_struct, c_abi, and vtable_thunks miss it.
	m4 := build_two_file_mir(false, 1, 99)
	p4 := build_cgu_plan(m4, true)
	kc1 := llvm_common_key(
		"cid",
		lib_path,
		"x86_64-unknown-linux-gnu",
		"default<O3>",
		3,
		m1,
		p1,
	)
	kc4 := llvm_common_key(
		"cid",
		lib_path,
		"x86_64-unknown-linux-gnu",
		"default<O3>",
		3,
		m4,
		p4,
	)
	expect_equal(kc1, kc4)?
	expect_true(
		kc1 != llvm_common_key(
			"cid",
			lib_path,
			"x86_64-unknown-linux-gnu",
			"default<O3>",
			3,
			m_abi,
			p_abi,
		)
	)?

	var m_vt = build_two_file_mir(false, 1, 41)
	m_vt.vtable_thunks["vt:0"] = 0

	p_vt := build_cgu_plan(m_vt, true)
	expect_true(
		kc1 != llvm_common_key(
			"cid",
			lib_path,
			"x86_64-unknown-linux-gnu",
			"default<O3>",
			3,
			m_vt,
			p_vt,
		)
	)?
	expect_true(
		cranelift_common_key(
			"cid",
			lib_path,
			"x86_64-unknown-linux-gnu",
			m1,
			p1,
		) != cranelift_common_key(
			"cid",
			lib_path,
			"x86_64-unknown-linux-gnu",
			m_vt,
			p_vt,
		)
	)?

	var m_cs1 = build_two_file_mir(false, 1, 41)
	m_cs1.structs.append(
		MirStruct(name: "Pair", field_types: [MIR_TY_INT], c_struct: false)
	)

	p_cs1 := build_cgu_plan(m_cs1, true)
	var m_cs2 = build_two_file_mir(false, 1, 41)
	m_cs2.structs.append(
		MirStruct(name: "Pair", field_types: [MIR_TY_INT], c_struct: true)
	)

	p_cs2 := build_cgu_plan(m_cs2, true)
	expect_true(
		llvm_common_key(
			"cid",
			lib_path,
			"x86_64-unknown-linux-gnu",
			"default<O3>",
			3,
			m_cs1,
			p_cs1,
		) != llvm_common_key(
			"cid",
			lib_path,
			"x86_64-unknown-linux-gnu",
			"default<O3>",
			3,
			m_cs2,
			p_cs2,
		)
	)?
	expect_true(p_cs1.struct_keys[0] != p_cs2.struct_keys[0])?
}

test "llvm_cgu_key invalidates MOP_IFACE_IS when another CGU boxes the concrete type" {
	var m1 = build_two_file_mir(false, 1, 41)
	m1.structs.append(MirStruct(name: "Iface", field_types: [], is_iface: true))
	m1.structs.append(MirStruct(name: "Impl", field_types: [MIR_TY_INT]))

	iface_ty := MIR_TY_STRUCT_BASE + 0
	impl_ty := MIR_TY_STRUCT_BASE + 1

	// Function in src/a.ms does MOP_IFACE_IS(iface_param, impl_ty).
	var fa = mir_func_new("m0__is_impl", false, 1, [iface_ty], MIR_TY_BOOL)
	fa.span = Span(file: 0, start: 0, end: 10)

	abb := fa.new_block()
	p0 := fa.emit(abb, MOP_LOCAL_LOAD, iface_ty, 0, 0, fa.span.clone())
	is_r := fa.emit(abb, MOP_IFACE_IS, MIR_TY_BOOL, p0, impl_ty, fa.span.clone())
	fa.terminate(abb, MOP_RET, is_r, 0, fa.span.clone())
	m1.funcs[0] = fa

	var m2 = m1.clone()

	// Function in src/b.ms starts boxing Impl as Iface.
	var fb = mir_func_new("m1__box_impl", false, 1, [impl_ty], iface_ty)
	fb.span = Span(file: 1, start: 0, end: 10)

	bbb := fb.new_block()
	bp := fb.emit(bbb, MOP_LOCAL_LOAD, impl_ty, 0, 0, fb.span.clone())
	bx := fb.emit(bbb, MOP_IFACE_BOX, iface_ty, bp, 0, fb.span.clone())
	fb.terminate(bbb, MOP_RET, bx, 0, fb.span.clone())
	m2.funcs[1] = fb

	p1 := build_cgu_plan(m1, true)
	p2 := build_cgu_plan(m2, true)
	k1 := llvm_cgu_key(
		"cid",
		"/nonexistent/llvm.so",
		"x86_64-unknown-linux-gnu",
		"default<O3>",
		3,
		m1,
		p1,
		p1.cgus[1],
	)
	k2 := llvm_cgu_key(
		"cid",
		"/nonexistent/llvm.so",
		"x86_64-unknown-linux-gnu",
		"default<O3>",
		3,
		m2,
		p2,
		p2.cgus[1],
	)
	expect_true(k1 != k2)?
}

test "emit_llvm_common_cgu_ir is invariant under pure body edit adding String? local" {
	opt_str := MIR_TY_NULLABLE_BASE + MIR_TY_STRING
	var m1 = build_two_file_mir(false, 1, 41)
	m1.structs.append(MirStruct(name: "UnusedDrop", field_types: [opt_str]))
	m1.owns_structs = [true]

	var m2 = m1.clone()
	m2.funcs[0].local_types.append(opt_str)

	p1 := build_cgu_plan(m1, true)
	p2 := build_cgu_plan(m2, true)
	k1 := llvm_common_key(
		"cid",
		"/nonexistent/llvm.so",
		"x86_64-unknown-linux-gnu",
		"default<O3>",
		3,
		m1,
		p1,
	)
	k2 := llvm_common_key(
		"cid",
		"/nonexistent/llvm.so",
		"x86_64-unknown-linux-gnu",
		"default<O3>",
		3,
		m2,
		p2,
	)
	expect_equal(k1, k2)?

	s1 := prepare_llvm_cgu_shared(m1, p1)
	s2 := prepare_llvm_cgu_shared(m2, p2)
	expect_equal(
		emit_llvm_common_cgu_ir(s1, m1, p1),
		emit_llvm_common_cgu_ir(s2, m2, p2),
	)?
}
