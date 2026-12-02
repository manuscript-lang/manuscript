import (
	canonicalize from "@std/os/fs.ms",
	dirname from "@std/os/path.ms",
	expect_equal from "@std/test/test.ms",

	map_project from "./map_calls.ms",
	call_view from "./map_views.ms",
	view_ascii from "./view_tree.ms",
	check_project_hir_tests from "@hir/check_project.ms",
	load_project_with_tests from "@project/loader.ms",
)

// The project calls (and, with `uses:`, the standard operations and constructors each uses)
// as `ms map` draws them; the `Int!` for `Result[Int, Failure]` is #7719.
test "draws the calls view of a checked project" {
	path := canonicalize("../../tests/commands/map/diagram-ascii/input/ms.toml")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	model := map_project(graph, hir, dirname(path))
	view := call_view(model, "calls", "", 3)
	expect_equal(
		view_ascii(view.root),
		"CALLS VIEW\n|- main  [fn] src/main.ms:7\n|  |- parse_total  [fn] src/shapes.ms:20\n|  |  |- area  [fn] src/shapes.ms:9\n|  |  |- read_number  [fn] src/shapes.ms:13\n|  |  |  `- uses: Failure, Int!, String.clone, String.parse_int\n|  |  `- uses: Int!.get_or, Shape\n|  `- core.print  effects: std.console.write\n`- main total  [test] src/main.ms:13\n   |- parse_total  [fn] src/shapes.ms:20\n   |  |- area  [fn] src/shapes.ms:9\n   |  |- read_number  [fn] src/shapes.ms:13\n   |  |  `- uses: Failure, Int!, String.clone, String.parse_int\n   |  `- uses: Int!.get_or, Shape\n   `- test.expect_equal\n",
	)?
}

test "draws the effects view: where each effect enters" {
	path := canonicalize("../../tests/commands/map/diagram-effects/input/ms.toml")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	model := map_project(graph, hir, dirname(path))
	view := call_view(model, "effects", "", 3)
	expect_equal(
		view_ascii(view.root),
		"EFFECTS VIEW\n`- main  effects: std.console.write\n   `- core.print  effects: std.console.write\n",
	)?
}

test "draws the errors view: who can fail and where ? passes errors up" {
	path := canonicalize("../../tests/commands/map/diagram-errors/input/ms.toml")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	model := map_project(graph, hir, dirname(path))
	view := call_view(model, "errors", "", 3)
	expect_equal(
		view_ascii(view.root),
		"ERRORS VIEW\n|- main total  passes errors up with ? in 1 place\n`- read_number  can fail with Failure\n",
	)?
}
