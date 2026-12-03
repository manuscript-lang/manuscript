// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	canonicalize,
	create_directory,
	remove,
	temporary_directory,
	write_file from "@std/os/fs.ms",
	dirname, join from "@std/os/path.ms",
	expect_equal from "@std/test/test.ms",

	map_project from "./map_calls.ms",
	call_view from "./map_views.ms",
	view_ascii from "./view_tree.ms",
	check_project_hir_tests from "@hir/check_project.ms",
	load_project_with_tests from "@project/loader.ms",
)

// The project calls (and, with `uses:`, the standard operations and constructors each
// uses) as `ms map` draws them.
test "draws the calls view of a checked project" {
	path := canonicalize("../../tests/commands/map/diagram-ascii/input/ms.toml")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	model := map_project(graph, hir, dirname(path))
	view := call_view(model, "calls", "", 3)
	expect_equal(
		view_ascii(view.root),
		"CALLS VIEW\n|- main  [fn] src/main.ms:7\n|  |- parse_total  [fn] src/shapes.ms:20\n|  |  |- area  [fn] src/shapes.ms:9\n|  |  |- read_number  [fn] src/shapes.ms:13\n|  |  |  `- uses: Failure, Result[Int, Failure], String.clone, String.parse_int\n|  |  `- uses: Result[Int, Failure].get_or, Shape\n|  `- core.print  effects: std.console.write\n`- main total  [test] src/main.ms:13\n   |- parse_total  [fn] src/shapes.ms:20\n   |  |- area  [fn] src/shapes.ms:9\n   |  |- read_number  [fn] src/shapes.ms:13\n   |  |  `- uses: Failure, Result[Int, Failure], String.clone, String.parse_int\n   |  `- uses: Result[Int, Failure].get_or, Shape\n   `- test.expect_equal\n",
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

// Effects describe what the program does when it runs: a function that prints has one,
// a test that prints has none.
test "a test carries no effects while a function that prints does" {
	root := temporary_directory("ms-map-test-")?
	write_file(
		join([root.clone(), "ms.toml"]),
		"[project]\nname = \"sample\"\nsource = \"./src\"\nentry = \"./src/main.ms\"\n",
	).wait()?
	create_directory(join([root.clone(), "src"]))?
	write_file(
		join([root.clone(), "src", "main.ms"]),
		"fn main() Int {\n\tprint(\"hi\")\n\treturn 0\n}\n\ntest \"prints\" {\n\tmain()\n\tprint(\"in test\")\n}\n",
	).wait()?

	manifest := join([root.clone(), "ms.toml"])
	graph := load_project_with_tests(manifest)?
	hir := check_project_hir_tests(graph)
	model := map_project(graph, hir, root.clone())
	void remove(root, true)

	for f in model.facts {
		if f.kind == "fn" { expect_equal(f.effects, ["std.console.write"])? }
		if f.kind == "test" { expect_equal(f.effects, [])? }
	}

	expect_equal(model.facts.length(), 2)?
}

// A function reaches what the standard functions it calls reach through their bodies
// (`ReadStream.next` reads the clock to bound a read), and so does a function that
// takes it as a value (`serve(handler: echo)`).
test "effects follow standard bodies, methods and function references" {
	path := canonicalize("../../examples/websocket-echo/ms.toml")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	model := map_project(graph, hir, dirname(path))
	view := call_view(model, "effects", "", 3)
	expect_equal(
		view_ascii(view.root),
		"EFFECTS VIEW\n|- echo  effects: std.clock.read\n`- main  effects: std.clock.read, std.console.write, std.net.listen\n   |- core.print  effects: std.console.write\n   `- net.serve  effects: std.net.listen\n",
	)?
}
