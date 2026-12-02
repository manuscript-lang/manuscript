import (
	canonicalize from "@std/os/fs.ms",
	expect_equal from "@std/test/test.ms",

	map_hints from "./map_hints.ms",
	check_project_hir_tests from "@hir/check_project.ms",
	load_project_with_tests from "@project/loader.ms",
)

// A function's name, where it is declared and where it is called, shows the function's
// type; a parameter that takes its argument shows `move`.
test "gives a function name its type" {
	path := canonicalize("../../tests/commands/map/diagram-html/input/ms.toml")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	paths := graph.modules.map(m => if m.is_stdlib { "" } else { "src/{m.id}.ms" })
	hints := map_hints(graph, hir, paths)
	shown := hints.filter(h => h.ty.starts_with("fn(")).map(h => h.ty.clone())
	expect_equal(shown.contains("fn() Int"), true)?
	expect_equal(shown.contains("fn(Shape) Int"), true)?
	expect_equal(shown.contains("fn(List[String]) Int"), true)?
}
