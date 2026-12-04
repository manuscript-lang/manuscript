// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	canonicalize,
	create_directory,
	remove,
	temporary_directory,
	write_file from "@std/os/fs.ms",
	join from "@std/os/path.ms",
	expect_contains, expect_equal, expect_true from "@std/test/test.ms",

	load_project, load_project_overlay from "./loader.ms",
	load_manifest from "./manifest.ms",
)

test "loads compiler/cli/ms.toml manifest and resolves dependencies" {
	m := load_manifest("../cli/ms.toml")?
	expect_equal(m.name, "compiler-cli")?
	expect_equal(m.entry, "src/main.ms")?
	expect_true(m.deps.get("@syntax") != null)?
	expect_true(m.deps.get("@project") != null)?
}

test "loads entire compiler/cli module graph with zero diagnostics" {
	graph := load_project("../cli/ms.toml")?
	expect_equal(graph.diags.length(), 0)?
	expect_true(graph.modules.length() >= 20)?
	expect_equal(graph.topo_order.length(), graph.modules.length())?
}

test "an overlay replaces the text of a file and the disk is not read for it" {
	path := canonicalize("src/loader.ms")?
	var overlay = Map[String, String]()
	overlay.add(path.clone(), "fn only_here() Void {\n}\n")

	graph := load_project_overlay(path, overlay)?
	module := graph.modules[(graph.path_to_id.get(path) or 0).to_int()]
	expect_equal(module.source, "fn only_here() Void {\n}\n")?
	expect_equal(module.ast.decls.length(), 1)?
}

test "missing project entry in ms.toml reports path does not exist at entry value" {
	root := temporary_directory("ms-project-entry-")?
	create_directory(join([root.clone(), "src"]))?

	manifest := join([root.clone(), "ms.toml"])
	write_file(
		manifest.clone(),
		"[project]\nname = \"project_check\"\nsource = \"src\"\nentry = \"src/main.ms\"\n",
	).wait()?

	graph := load_project(manifest)?
	expect_equal(graph.problems.length(), 1)?
	expect_equal(graph.problems[0].offset, 56)?
	expect_contains(graph.problems[0].message, "path does not exist:")?
	expect_contains(graph.problems[0].message, "src/main.ms")?
	expect_contains(
		graph.problems[0].message,
		"this path comes from ms.toml, so create it or correct the value there",
	)?
	void remove(root, true)
}
