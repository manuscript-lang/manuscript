// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

import (
	canonicalize from "@std/os/fs.ms",
	expect_equal, expect_true from "@std/test/test.ms",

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
