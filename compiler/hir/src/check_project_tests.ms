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
	HK_RETURN,
	HirFunc,
	PURITY_EFFECTFUL from "./hir.ms",
	TY_ERROR, TY_INT, TY_STRING, TY_VOID from "./types.ms",
	AST_NONE, NK_TEST_DECL from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
	span_none from "@syntax/span.ms",
)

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

fn test_file_label(path String) String {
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

// The test entry: `main` returns `run_test_files([runner, ...])`, one runner per file
// with tests, in module order.
// `test_mods[k]` is the module of test `k`; the tests of a module are consecutive.
export fn synthesize_test_main(
	var cx Checker,
	test_fids List[UInt32],
	test_mods List[Int],
	run_files,
	run_plain UInt32,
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

		runners.append(synthesize_file_runner(cx, file, tests, indices, run_plain))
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
	var test_fids List[UInt32],
	var test_names List[String],
	var test_mods List[Int],
) Void {
	var res_void = TY_ERROR

	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		mod := graph.modules[mi]
		if mod.is_stdlib { continue }

		flabel := test_file_label(mod.path)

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
			if res_void == TY_ERROR {
				res_void = cx.make_result_ty(TY_VOID)
			}

			tid := cx.hir.funcs.length().to_uint32() or 0
			t_sym := f"__ms_test_{test_fids.length()}"
			cx.body_nodes.append(mod.ast.rhs(decl))
			cx.body_mod_ids.append(mi)
			cx.fn_decl_nodes.append(AST_NONE)
			cx.fn_substs.append(Map[String, UInt32]())
			cx.hir.funcs.append(
				HirFunc(
					id: tid,
					name: t_sym,
					exported: false,
					is_extern: false,
					purity: PURITY_EFFECTFUL,
					param_names: [],
					param_types: [],
					ret_type: res_void,
					local_names: [],
					local_types: [],
					local_mut: [],
					body: HIR_NONE,
					span: mod.ast.span(decl).clone(),
				)
			)
			test_fids.append(tid)
			test_names.append(f"{flabel}::{tname}")
			test_mods.append(mi)
		}
	}
}
// What a module's own declaration of `name` may not do: reuse a name the language
// declares, or one of the module's own.
