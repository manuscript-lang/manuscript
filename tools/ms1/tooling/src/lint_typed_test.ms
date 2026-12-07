import (
	canonicalize from "@std/os/fs.ms",
	expect_equal from "@std/test/test.ms",

	lint_typed from "./lint_typed.ms",
	type_meta from "./lint_types.ms",
	check_project_hir_tests from "@hir/check_project.ms",
	load_project_with_tests from "@project/loader.ms",
)

// `CODE line:column` of a finding at `offset` of `source`; a tab counts four columns.
fn placed(source, code String, offset UInt32) String {
	bytes := source.to_bytes()
	var line = 1
	var column = 1

	for i in 0..offset.to_int() {
		if bytes[i] == 10 {
			line += 1
			column = 1
		} else if bytes[i] == 9 {
			column += 4
		} else {
			column += 1
		}
	}

	return f"{code} {line}:{column}"
}

// The typed rules report what the C lint recorded in `tests/commands/check/lint-terse`.
test "reports the terse rules that need types where the C lint does" {
	path := canonicalize("../../../tests/commands/check/lint-terse/input/main.ms")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	meta := type_meta(hir)
	source := graph.modules[0].source.clone()
	found := lint_typed(source, graph.modules[0].ast, hir, graph.modules[0].id, meta)
	expect_equal(
		found.map(f => placed(source, f.code, f.start)),
		[
			"MSL118 7:20", "MSL118 8:19", "MSL118 10:26", "MSL134 58:14",
			"MSL134 59:14", "MSL135 69:14", "MSL132 81:35", "MSL130 86:7", "MSL131 87:5"
		],
	)?
}

test "rewrites length comparisons to is_empty" {
	path := canonicalize("../../../tests/commands/check/lint-terse/input/main.ms")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	meta := type_meta(hir)
	found := lint_typed(
		graph.modules[0].source,
		graph.modules[0].ast,
		hir,
		graph.modules[0].id,
		meta,
	)
	fixes := found.filter(f => f.has_fix).map(f => f.replacement.clone())
	expect_equal(fixes, ["xs.is_empty()", "not m.is_empty()", "text.is_empty()"])?
}

test "reports a two-arm match of a nullable or a Result where the C lint does" {
	path := canonicalize(
		"../../../tests/commands/check/lint-two-arm-match/input/main.ms"
	)?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	meta := type_meta(hir)
	source := graph.modules[0].source.clone()
	found := lint_typed(source, graph.modules[0].ast, hir, graph.modules[0].id, meta)
	expect_equal(
		found.map(f => placed(source, f.code, f.start)),
		["MSL108 6:12", "MSL109 13:12"],
	)?
}

test "reports a dropped promise and a loop that never waits where the C lint does" {
	path := canonicalize("../../../tests/commands/check/lint-promises/input/main.ms")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	meta := type_meta(hir)
	source := graph.modules[0].source.clone()
	found := lint_typed(source, graph.modules[0].ast, hir, graph.modules[0].id, meta)
	expect_equal(
		found.map(f => placed(source, f.code, f.start)),
		["MSL115 8:5", "MSL111 10:11"],
	)?
}

test "reports an unreachable statement where the C lint does" {
	path := canonicalize("../../../tests/commands/check/lint-unreachable/input/main.ms")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	meta := type_meta(hir)
	source := graph.modules[0].source.clone()
	found := lint_typed(source, graph.modules[0].ast, hir, graph.modules[0].id, meta)
	expect_equal(found.map(f => placed(source, f.code, f.start)), ["MSL103 3:5"])?
}

test "reports a function that calls itself on every path where the C lint does" {
	path := canonicalize("../../../tests/commands/check/lint-recursion/input/main.ms")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	meta := type_meta(hir)
	source := graph.modules[0].source.clone()
	found := lint_typed(source, graph.modules[0].ast, hir, graph.modules[0].id, meta)
	expect_equal(
		found.map(f => placed(source, f.code, f.start)),
		["MSL112 1:1", "MSL112 8:1"],
	)?
}

test "reports an unreachable statement where the C lint does" {
	path := canonicalize("../../../tests/commands/check/lint-unreachable/input/main.ms")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	meta := type_meta(hir)
	source := graph.modules[0].source.clone()
	found := lint_typed(source, graph.modules[0].ast, hir, graph.modules[0].id, meta)
	expect_equal(found.map(f => placed(source, f.code, f.start)), ["MSL103 3:5"])?
}

test "reports a function that calls itself on every path where the C lint does" {
	path := canonicalize("../../../tests/commands/check/lint-recursion/input/main.ms")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	meta := type_meta(hir)
	source := graph.modules[0].source.clone()
	found := lint_typed(source, graph.modules[0].ast, hir, graph.modules[0].id, meta)
	expect_equal(
		found.map(f => placed(source, f.code, f.start)),
		["MSL112 1:1", "MSL112 8:1"],
	)?
}

test "reports a capitalized match binding that names a type or case where the C lint does" {
	path := canonicalize(
		"../../../tests/commands/check/lint-payload-shadow/input/main.ms"
	)?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	meta := type_meta(hir)
	source := graph.modules[0].source.clone()
	found := lint_typed(source, graph.modules[0].ast, hir, graph.modules[0].id, meta)
	expect_equal(
		found.map(f => placed(source, f.code, f.start)),
		["MSL106 16:16", "MSL106 17:17", "MSL106 18:15"],
	)?
}

test "reports a resource closed without its flush where the C lint does" {
	path := canonicalize("../../../tests/commands/check/lint-unflushed/input/main.ms")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	meta := type_meta(hir)
	source := graph.modules[0].source.clone()
	found := lint_typed(source, graph.modules[0].ast, hir, graph.modules[0].id, meta)
	expect_equal(
		found.filter(
			f => f.code == "MSL114"
		).map(f => placed(source, f.code, f.start)),
		["MSL114 14:5"],
	)?
}
