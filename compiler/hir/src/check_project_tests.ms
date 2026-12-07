// Synthesizes the test runner entry for a project's test blocks.
import (
	fn_value from "./check_expr.ms",
	Checker from "./check_state.ms",
	HIR_NONE,
	HK_BLOCK,
	HK_CALL,
	HK_CLOSURE,
	HK_EXPR_STMT,
	HK_INT_LIT,
	HK_LIST_LIT,
	HK_LOCAL_GET,
	HK_RES_OK,
	HK_RETURN,
	HirFunc,
	PURITY_EFFECTFUL,
	PURITY_TOTAL from "./hir.ms",
	TY_ANY,
	TY_ERROR,
	TY_INT,
	TY_NEVER,
	TY_NULL,
	TY_STRING,
	TY_VOID,
	is_fn_ty,
	is_nullable_ty,
	is_promise_ty,
	is_result_ty from "./types.ms",
	AST_NONE, NK_TEST_DECL from "@syntax/ast.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	Span, span_none from "@syntax/span.ms",
)

// Validated `make_fixture` factory and optional `TestHooks` methods for a test module.
export type ModuleFixture {
	factory_fid, fixture_ty UInt32
	before_all, before_each, after_each, after_all, runner_fid UInt32?
}

// Multi-module HIR builder: merges all modules in `graph.topo_order` into one
// unified HirModule with mangled cross-module symbols and resolved imports.
export fn compute_line_starts(src String) List[UInt32] {
	var starts = List[UInt32]()
	starts.append(0)

	bytes := src.view_bytes()
	for i in 0..bytes.length() {
		if bytes.get(i) == 10 {
			starts.append((i + 1).to_uint32() or 0)
		}
	}
	return starts
}

// The name a test's file goes by: its path under the program's source root, else under
// the nearest `src/`, else the file name.
fn test_file_label(path, root String) String {
	prefix := if root.ends_with(
		"/"
	) { root.clone() } else { f"{root}/" }
	if not root.is_empty() and path.starts_with(prefix) {
		return path.slice(prefix.length(), path.length())
	}

	src_idx := path.index_of("/src/")
	if src_idx != null {
		return path.slice(src_idx + 1, path.length())
	}

	var last = -1
	bytes := path.view_bytes()

	for i in 0..bytes.length() {
		b := bytes.get(i)
		if b == 47 or b == 92 { last = i }
	}

	if last >= 0 and last + 1 < path.length() {
		return path.slice(last + 1, path.length())
	}

	return path.clone()
}

fn is_concrete_fixture_type(cx Checker, ty UInt32) Bool {
	if (
		ty == TY_ERROR
		or ty == TY_VOID
		or ty == TY_NULL
		or ty == TY_ANY
		or ty == TY_NEVER
	) {
		return false
	}
	if cx.iface_types.contains(
		ty
	) or cx.is_free_type_variable(
		ty
	) { return false }
	if is_fn_ty(ty) or is_nullable_ty(ty) or is_result_ty(ty) or is_promise_ty(ty) {
		return false
	}

	return true
}

fn valid_hook_method(cx Checker, mfid, res_void UInt32) Bool {
	fi := mfid.to_int()
	mf := cx.hir.funcs[fi]
	mdecl := cx.fn_decl_nodes[fi]

	if mdecl != AST_NONE {
		mmod := cx.body_mod_ids[fi]
		if not cx.mod_asts[mmod].type_params(
			mdecl
		).is_empty() { return false }
	}

	if mf.param_types.length() != 1 { return false }
	if mf.param_is_var.is_empty() or not mf.param_is_var[0] { return false }
	if not mf.param_modes.is_empty() and mf.param_modes[0] != 0 { return false }

	return mf.ret_type == res_void
}

fn resolve_module_fixture(
	var cx Checker,
	mod Module,
	mi Int,
	mod_fns List[Map[String, UInt32]],
	res_void UInt32,
) ModuleFixture? {
	factory := mod_fns[mi].get("make_fixture")
	if factory == null { return null }

	fi := factory.to_int()
	f := cx.hir.funcs[fi]
	decl := cx.fn_decl_nodes[fi]
	is_gen := decl != AST_NONE and not mod.ast.type_params(decl).is_empty()

	if is_gen or not f.param_types.is_empty() {
		cx.report(
			f.span.clone(),
			"MS3000",
			"make_fixture must be a nongeneric zero-argument function; declare fn make_fixture() ConcreteFixture",
		)
		return null
	}

	ret := f.ret_type
	saved_mod := cx.scope_mod
	cx.scope_mod = mi

	before_all := cx.lookup_method_fn(ret, "before_all")
	before_each := cx.lookup_method_fn(ret, "before_each")
	after_each := cx.lookup_method_fn(ret, "after_each")
	after_all := cx.lookup_method_fn(ret, "after_all")
	cx.scope_mod = saved_mod

	hooks_ok := (
		is_concrete_fixture_type(cx, ret)
		and (before_all == null or valid_hook_method(cx, before_all, res_void))
		and (
			before_each == null
			or valid_hook_method(cx, before_each, res_void)
		)
		and (after_each == null or valid_hook_method(cx, after_each, res_void))
		and (after_all == null or valid_hook_method(cx, after_all, res_void))
	)

	if not hooks_ok {
		cx.report(
			f.span.clone(),
			"MS3000",
			"make_fixture must return a concrete type implementing @std/test/test.ms TestHooks; return your fixture type and declare any of fn var Fixture.before_all(), before_each(), after_each() and after_all() with no arguments returning Void!",
		)
		return null
	}

	return ModuleFixture(
		factory_fid: factory,
		fixture_ty: ret,
		before_all: before_all,
		before_each: before_each,
		after_each: after_each,
		after_all: after_all,
		runner_fid: null,
	)
}

fn wrap_file_runner(
	var cx Checker,
	file Int,
	call,
	int_list,
	runner_ty UInt32,
	move sp Span,
) UInt32 {
	stmt := cx.hir.add_node(HK_EXPR_STMT, TY_VOID, call, 0, sp.clone())
	body_ex := cx.hir.push_extra(stmt)
	body := cx.hir.add_node(HK_BLOCK, TY_VOID, body_ex, 1, sp.clone())
	rid := cx.hir.funcs.length().to_uint32() or 0
	cx.body_nodes.append(AST_NONE)
	cx.body_mod_ids.append(0)
	cx.fn_decl_nodes.append(AST_NONE)
	cx.fn_substs.append(Map[String, UInt32]())
	cx.hir.funcs.append(
		HirFunc(
			id: rid,
			name: f"__ms_runner_{file}",
			exported: false,
			is_extern: false,
			purity: PURITY_EFFECTFUL,
			param_names: ["__env", "selected", "results"],
			param_types: [TY_INT, int_list, TY_STRING],
			ret_type: TY_VOID,
			local_names: ["__env", "selected", "results"],
			local_types: [TY_INT, int_list, TY_STRING],
			local_mut: [true, false, false],
			body: body,
			span: sp.clone(),
			param_is_var: [true, false, false],
			param_defaults: [HIR_NONE, HIR_NONE, HIR_NONE],
		)
	)
	return cx.hir.add_node(HK_CLOSURE, runner_ty, rid, HIR_NONE, sp)
}

// Synthesizes a no-op hook closure `(var fixture F) Void! => ok()` for an omitted
// `TestHooks` lifecycle method.
fn synthesize_noop_hook(
	var cx Checker,
	file Int,
	hook_name String,
	fixture_ty,
	res_void UInt32,
) UInt32 {
	sp := span_none()
	hook_ty := cx.intern_fn_ty_vars([fixture_ty], [true], res_void)
	ok_val := cx.hir.add_node(HK_RES_OK, res_void, HIR_NONE, 0, sp.clone())
	ret := cx.hir.add_node(HK_RETURN, TY_VOID, ok_val, 0, sp.clone())
	body_ex := cx.hir.push_extra(ret)
	body := cx.hir.add_node(HK_BLOCK, TY_VOID, body_ex, 1, sp.clone())
	hid := cx.hir.funcs.length().to_uint32() or 0
	cx.body_nodes.append(AST_NONE)
	cx.body_mod_ids.append(0)
	cx.fn_decl_nodes.append(AST_NONE)
	cx.fn_substs.append(Map[String, UInt32]())
	cx.hir.funcs.append(
		HirFunc(
			id: hid,
			name: f"__ms_noop_{hook_name}_{file}",
			exported: false,
			is_extern: false,
			purity: PURITY_TOTAL,
			param_names: ["__env", "fixture"],
			param_types: [TY_INT, fixture_ty],
			ret_type: res_void,
			local_names: ["__env", "fixture"],
			local_types: [TY_INT, fixture_ty],
			local_mut: [true, true],
			body: body,
			span: sp.clone(),
			param_is_var: [true, true],
			param_defaults: [HIR_NONE, HIR_NONE],
		)
	)
	return cx.hir.add_node(HK_CLOSURE, hook_ty, hid, HIR_NONE, sp)
}

fn hook_closure(
	var cx Checker,
	file Int,
	hook_name String,
	hook_fid UInt32?,
	fixture_ty,
	res_void UInt32,
) UInt32 {
	if hook_fid != null {
		return fn_value(cx, hook_fid, span_none())
	}
	return synthesize_noop_hook(cx, file, hook_name, fixture_ty, res_void)
}

// The runner closure of one test file: calls the runtime's `run_plain_file` with the
// file's tests, as closures, and their indices; the entry hands one such closure per
// file to `run_test_files`.
fn synthesize_file_runner(
	var cx Checker,
	file Int,
	tests,
	indices List[UInt32],
	run_plain UInt32,
) UInt32 {
	sp := span_none()
	int_list := cx.intern_list_ty(TY_INT)
	test_list := cx.intern_list_ty(cx.intern_fn_ty([], cx.make_result_ty(TY_VOID)))
	runner_ty := cx.intern_fn_ty([int_list, TY_STRING], TY_VOID)
	closures := tests.map(t => fn_value(cx, t, sp.clone()))
	tests_ex := cx.hir.push_extra(closures.length().to_uint32() or 0)
	for c in closures { _p := cx.hir.push_extra(c) }

	tests_lit := cx.hir.add_node(HK_LIST_LIT, test_list, tests_ex, 0, sp.clone())
	indices_ex := cx.hir.push_extra(indices.length().to_uint32() or 0)
	for n in indices { _p := cx.hir.push_extra(n) }

	indices_lit := cx.hir.add_node(HK_LIST_LIT, int_list, indices_ex, 0, sp.clone())
	file_id := cx.hir.add_int(file)
	file_lit := cx.hir.add_node(HK_INT_LIT, TY_INT, file_id, 0, sp.clone())
	selected := cx.hir.add_node(HK_LOCAL_GET, int_list, 1, 0, sp.clone())
	results := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, 2, 0, sp.clone())
	args := [file_lit, tests_lit, indices_lit, selected, results]
	call_ex := cx.hir.push_extra(args.length().to_uint32() or 0)
	for a in args { _p := cx.hir.push_extra(a) }

	call := cx.hir.add_node(
		HK_CALL,
		cx.hir.funcs[run_plain.to_int()].ret_type,
		run_plain,
		call_ex,
		sp.clone(),
	)
	return wrap_file_runner(cx, file, call, int_list, runner_ty, sp)
}

// The runner closure of one fixture test file: calls `run_fixture_file[F]` with
// `make_fixture`, the four lifecycle hooks (no-op closures where omitted), the file's
// tests (each taking `var fixture F`), and their global indices.
fn synthesize_fixture_file_runner(
	var cx Checker,
	file Int,
	tests,
	indices List[UInt32],
	mod_fx ModuleFixture,
	run_fixture_inst UInt32,
) UInt32 {
	sp := span_none()
	int_list := cx.intern_list_ty(TY_INT)
	res_void := cx.make_result_ty(TY_VOID)
	test_fn_ty := cx.intern_fn_ty_vars([mod_fx.fixture_ty], [true], res_void)
	test_list := cx.intern_list_ty(test_fn_ty)
	runner_ty := cx.intern_fn_ty([int_list, TY_STRING], TY_VOID)
	make_val := fn_value(cx, mod_fx.factory_fid, sp.clone())
	before_all := hook_closure(
		cx,
		file,
		"before_all",
		mod_fx.before_all,
		mod_fx.fixture_ty,
		res_void,
	)
	before_each := hook_closure(
		cx,
		file,
		"before_each",
		mod_fx.before_each,
		mod_fx.fixture_ty,
		res_void,
	)
	after_each := hook_closure(
		cx,
		file,
		"after_each",
		mod_fx.after_each,
		mod_fx.fixture_ty,
		res_void,
	)
	after_all := hook_closure(
		cx,
		file,
		"after_all",
		mod_fx.after_all,
		mod_fx.fixture_ty,
		res_void,
	)
	closures := tests.map(t => fn_value(cx, t, sp.clone()))
	tests_ex := cx.hir.push_extra(closures.length().to_uint32() or 0)
	for c in closures { _p := cx.hir.push_extra(c) }

	tests_lit := cx.hir.add_node(HK_LIST_LIT, test_list, tests_ex, 0, sp.clone())
	indices_ex := cx.hir.push_extra(indices.length().to_uint32() or 0)
	for n in indices { _p := cx.hir.push_extra(n) }

	indices_lit := cx.hir.add_node(HK_LIST_LIT, int_list, indices_ex, 0, sp.clone())
	file_id := cx.hir.add_int(file)
	file_lit := cx.hir.add_node(HK_INT_LIT, TY_INT, file_id, 0, sp.clone())
	selected := cx.hir.add_node(HK_LOCAL_GET, int_list, 1, 0, sp.clone())
	results := cx.hir.add_node(HK_LOCAL_GET, TY_STRING, 2, 0, sp.clone())
	args := [
		file_lit, make_val, before_all, before_each, after_each, after_all, tests_lit,
		indices_lit, selected, results
	]
	call_ex := cx.hir.push_extra(args.length().to_uint32() or 0)
	for a in args { _p := cx.hir.push_extra(a) }

	call := cx.hir.add_node(
		HK_CALL,
		cx.hir.funcs[run_fixture_inst.to_int()].ret_type,
		run_fixture_inst,
		call_ex,
		sp.clone(),
	)
	return wrap_file_runner(cx, file, call, int_list, runner_ty, sp)
}

// The test entry: `main` returns `run_test_files([runner, ...])`, one runner per file
// with tests, in module order.
// `test_mods[k]` is the module of test `k`; the tests of a module are consecutive.
export fn synthesize_test_main(
	var cx Checker,
	test_fids List[UInt32],
	test_mods List[Int],
	run_files,
	run_plain UInt32,
	mod_fixtures Map[Int, ModuleFixture],
) Void {
	sp := span_none()
	var runners = List[UInt32]()
	var k = 0
	var file = 0

	while k < test_fids.length() {
		module := test_mods[k]
		var tests = List[UInt32]()
		var indices = List[UInt32]()

		while k < test_fids.length() and test_mods[k] == module {
			tests.append(test_fids[k])

			index_id := cx.hir.add_int(k)
			indices.append(cx.hir.add_node(HK_INT_LIT, TY_INT, index_id, 0, sp.clone()))
			k += 1
		}

		fx := mod_fixtures.get(module)

		if fx != null {
			rfid := fx.runner_fid

			if rfid != null {
				runners.append(
					synthesize_fixture_file_runner(
						cx,
						file,
						tests,
						indices,
						fx,
						rfid,
					)
				)
			} else {
				runners.append(
					synthesize_file_runner(
						cx,
						file,
						tests,
						indices,
						run_plain,
					)
				)
			}
		} else {
			runners.append(synthesize_file_runner(cx, file, tests, indices, run_plain))
		}

		file += 1
	}

	runner_list := cx.intern_list_ty(
		cx.intern_fn_ty([cx.intern_list_ty(TY_INT), TY_STRING], TY_VOID)
	)
	list_ex := cx.hir.push_extra(runners.length().to_uint32() or 0)
	for r in runners { _p := cx.hir.push_extra(r) }

	runners_lit := cx.hir.add_node(HK_LIST_LIT, runner_list, list_ex, 0, sp.clone())
	call_ex := cx.hir.push_extra(1)
	_arg := cx.hir.push_extra(runners_lit)
	call := cx.hir.add_node(
		HK_CALL,
		cx.hir.funcs[run_files.to_int()].ret_type,
		run_files,
		call_ex,
		sp.clone(),
	)
	ret := cx.hir.add_node(HK_RETURN, TY_VOID, call, 0, sp.clone())
	body_ex := cx.hir.push_extra(ret)
	body := cx.hir.add_node(HK_BLOCK, TY_VOID, body_ex, 1, sp.clone())
	mfid := cx.hir.funcs.length().to_uint32() or 0
	cx.body_nodes.append(AST_NONE)
	cx.body_mod_ids.append(0)
	cx.fn_decl_nodes.append(AST_NONE)
	cx.fn_substs.append(Map[String, UInt32]())
	cx.hir.funcs.append(
		HirFunc(
			id: mfid,
			name: "main",
			exported: true,
			is_extern: false,
			purity: PURITY_EFFECTFUL,
			param_names: [],
			param_types: [],
			ret_type: TY_INT,
			local_names: [],
			local_types: [],
			local_mut: [],
			body: body,
			span: sp,
		)
	)
}

// The `// ms: words NUMBER TEXT` lines at the top of a file, one `NUMBER TEXT` per
// line.
export fn header_status_words(source String) String {
	var words = ""

	for line in source.lines() {
		text := line.trim()
		if text.is_empty() { continue }
		if not text.starts_with("//") { break }

		rest := text.cut_prefix("// ms: words ")
		if rest != null { words = f"{words}{rest}\n" }
	}

	return words
}

// Registers each test block of the program's own modules as a function, so its body is
// checked with the rest of the program, as C does; a test build also runs them.
export fn register_tests(
	var cx Checker,
	graph ProjectGraph,
	mod_fns List[Map[String, UInt32]],
	var test_fids List[UInt32],
	var test_names List[String],
	var test_mods List[Int],
	var mod_fixtures Map[Int, ModuleFixture],
) Void {
	var res_void = TY_ERROR

	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		mod := graph.modules[mi]
		if mod.is_stdlib { continue }

		has_tests := mod.ast.decls.any(d => mod.ast.tag(d) == NK_TEST_DECL)
		if not has_tests { continue }

		if res_void == TY_ERROR {
			res_void = cx.make_result_ty(TY_VOID)
		}

		mod_fx := resolve_module_fixture(cx, mod, mi, mod_fns, res_void)
		if mod_fx != null {
			mod_fixtures[mi] = mod_fx.clone()
		}

		flabel := test_file_label(mod.path, graph.source_root)

		for decl in mod.ast.decls {
			if mod.ast.tag(
				decl
			) != NK_TEST_DECL { continue }

			raw_name := mod.ast.strings.get(mod.ast.lhs(decl))
			tname := if raw_name.starts_with("\"") and raw_name.length() >= 2 {
				raw_name.slice(1, raw_name.length() - 1)
			} else {
				raw_name.clone()
			}
			tid := cx.hir.funcs.length().to_uint32() or 0
			t_sym := f"__ms_test_{test_fids.length()}"
			cx.body_nodes.append(mod.ast.rhs(decl))
			cx.body_mod_ids.append(mi)
			cx.fn_decl_nodes.append(AST_NONE)
			cx.fn_substs.append(Map[String, UInt32]())

			var pnames = List[String]()
			var ptypes = List[UInt32]()
			var pvars = List[Bool]()
			var pdefs = List[UInt32]()

			if mod_fx != null {
				pnames.append("fixture")
				ptypes.append(mod_fx.fixture_ty)
				pvars.append(true)
				pdefs.append(HIR_NONE)
			}

			cx.hir.funcs.append(
				HirFunc(
					id: tid,
					name: t_sym,
					exported: false,
					is_extern: false,
					purity: PURITY_EFFECTFUL,
					param_names: pnames,
					param_types: ptypes,
					ret_type: res_void,
					local_names: [],
					local_types: [],
					local_mut: [],
					body: HIR_NONE,
					span: mod.ast.span(decl).clone(),
					param_is_var: pvars,
					param_defaults: pdefs,
				)
			)
			test_fids.append(tid)
			test_names.append(f"{flabel}::{tname}")
			test_mods.append(mi)
		}
	}
}
