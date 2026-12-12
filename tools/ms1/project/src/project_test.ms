// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	BytesBuilder from "@std/bytes.ms",
	canonicalize,
	create_directory,
	remove,
	temporary_directory,
	write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	expect_contains, expect_equal, expect_true from "@std/test/test.ms",

	StdParseCache,
	load_project,
	load_project_overlay,
	load_project_overlay_cached from "./loader.ms",
	load_manifest from "./manifest.ms",
)

test "loads tools/ms1/cli/ms.toml manifest and resolves dependencies" {
	m := load_manifest("../cli/ms.toml")?
	expect_equal(m.name, "compiler-cli")?
	expect_equal(m.entry, "src/main.ms")?
	expect_true(m.deps.get("@syntax") != null)?
	expect_true(m.deps.get("@project") != null)?
}

test "loads entire tools/ms1/cli module graph with zero diagnostics" {
	graph := load_project("../cli/ms.toml")?
	expect_equal(graph.diags.length(), 0)?
	expect_true(graph.modules.length() >= 20)?
	expect_equal(graph.topo_order.length(), graph.modules.length())?
}

test "an overlay replaces the text of a file and the disk is not read for it" {
	path := canonicalize("src/loader.ms")?
	var overlay = Map[String, String]()
	overlay.add(path.clone(), "fn only_here() Void {\n\treturn\n}\n")

	graph := load_project_overlay(path, overlay)?
	module := graph.modules[(graph.path_to_id.get(path) or 0).to_int()]
	expect_equal(module.source, "fn only_here() Void {\n\treturn\n}\n")?
	expect_equal(module.ast.decls.length(), 1)?
}

test "missing project entry in ms.toml reports path does not exist at entry value" {
	root := temporary_directory("ms-project-entry-")?
	create_directory(lexical_path(root.clone()).join(["src"]).text)?

	manifest := lexical_path(root.clone()).join(["ms.toml"]).text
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
		"this path comes from ms.toml, so create it or correct the value there"
	)?
	void remove(root, true)
}

test "a file that is not UTF-8 loads with one parse diagnostic at its first bad byte" {
	root := temporary_directory("ms-not-utf8-")?
	path := lexical_path(root.clone()).join(["main.ms"]).text
	bytes := "fn main() Void {\n\tprint(\"?\")\n}\n".to_bytes()
	var raw = BytesBuilder()
	raw.append_bytes(bytes.slice(0, 25).get())
	raw.append(255)
	raw.append_bytes(bytes.slice(26, bytes.length()).get())
	write_file(path.clone(), raw.build()).wait()?

	graph := load_project(path)?
	module := graph.modules[0]
	expect_equal(module.ast.diags.length(), 1)?
	expect_equal(module.ast.diags[0].span.start, 25)?
	expect_contains(module.ast.diags[0].message, "source must be valid UTF-8")?
	expect_contains(module.source, "\u{FFFD}")?
	void remove(root, true)
}

test "StdParseCache reuses parsed stdlib ASTs and retags file IDs" {
	root := temporary_directory("ms-std-cache-")?
	a := lexical_path(root.clone()).join(["a.ms"]).text
	b := lexical_path(root.clone()).join(["b.ms"]).text
	c := lexical_path(root.clone()).join(["c.ms"]).text
	write_file(
		a.clone(),
		"import Bytes from \"@std/bytes.ms\"\nfn main() Int => Bytes.empty().length()\n",
	).wait()?
	write_file(
		b.clone(),
		"import join from \"@std/os/path.ms\"\nimport Bytes from \"@std/bytes.ms\"\nfn f() Int => join([\"a\"]).length() + Bytes.empty().length()\n",
	).wait()?
	write_file(c.clone(), "import f from \"./b.ms\"\nfn main() Int => f()\n").wait()?

	var cache = StdParseCache()
	g1 := load_project_overlay_cached(a, Map[String, String](), cache)?
	expect_equal(g1.diags.length(), 0)?
	expect_true(cache.entries.length() >= 1)?

	var bytes_path = ""
	var bytes_id_1 UInt32 = 0

	for m in g1.modules {
		if m.is_stdlib and m.path.ends_with("bytes.ms") {
			bytes_path = m.path.clone()
			bytes_id_1 = m.id
		}
	}

	expect_true(not bytes_path.is_empty())?

	// Loading c puts @std/bytes.ms at a different module ID than in g1; verify every
	// non-sentinel span in the cached stdlib AST is retagged to the new module ID.
	g2 := load_project_overlay_cached(c, Map[String, String](), cache)?
	expect_equal(g2.diags.length(), 0)?

	var checked_std = 0
	var bytes_id_2 = bytes_id_1

	for m in g2.modules {
		if not m.is_stdlib { continue }

		checked_std += 1
		if m.path == bytes_path { bytes_id_2 = m.id }
		for i in 1..m.ast.spans.length().to_int_wrapping() {
			expect_equal(m.ast.spans[i].file, m.id)?
		}
		for entry in m.ast.name_spans.entries() {
			expect_equal(entry.value.file, m.id)?
		}
		for entry in m.ast.let_head_spans.entries() {
			expect_equal(entry.value.file, m.id)?
		}
	}

	expect_true(checked_std >= 2)?
	expect_true(bytes_id_2 != bytes_id_1)?

	// An overlay for a cached stdlib path must take precedence over StdParseCache.
	var ov = Map[String, String]()
	ov.add(bytes_path.clone(), "export fn custom_overlay() Int => 7\n")

	g3 := load_project_overlay_cached(a, ov, cache)?
	bytes_mod := g3.modules[(g3.path_to_id.get(bytes_path) or 0).to_int()]
	expect_equal(bytes_mod.source, "export fn custom_overlay() Int => 7\n")?
	void remove(root, true)
}
