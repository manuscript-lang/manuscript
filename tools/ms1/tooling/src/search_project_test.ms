// ms: allow_effect std.system.read
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	canonicalize,
	create_directory,
	remove,
	temporary_directory,
	write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	expect_equal from "@std/test/test.ms",

	map_project from "./map_calls.ms",
	ProjectMatch, project_matches from "./search_project.ms",
	check_project_hir_tests from "@hir/check_project.ms",
	load_project_with_tests from "@project/loader.ms",
)

// The matches of `query` in the project of the `ms map` fixture, as `ms search` words
// them.
fn fixture_matches(query &String) List[ProjectMatch]! {
	path := canonicalize("tests/fixtures/ascii/ms.toml")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph.clone())
	model := map_project(graph.clone(), hir.clone(), lexical_path(path).dirname().text)
	return ok(
		project_matches(
			graph, hir, model, lexical_path(path).dirname().text, query
		)
	)
}

test "lists a function with its header, place and the calls that use it" {
	found := fixture_matches("read_number")?
	expect_equal(found.length(), 1)?

	m := found[0]
	expect_equal(
		f"{m.name} {m.kind} {m.path}:{m.line}:{m.column}",
		"read_number fn src/shapes.ms:13:4"
	)?
	expect_equal(m.signature, "fn read_number(text String) Int!Failure")?
	expect_equal(m.effects, "effects: pure (ambient authority only)")?
	expect_equal(m.uses.length(), 1)?
}

test "lists a type with its uses in its own module and in another" {
	found := fixture_matches("Shape")?
	expect_equal(found.length(), 1)?

	m := found[0]
	expect_equal(f"{m.kind} {m.kind_number}", "type 5")?
	expect_equal(m.uses.length() > 1, true)?
}

test "lists nothing for a name no declaration fits" {
	expect_equal(fixture_matches("zzzzqq")?.length(), 0)?
}

test "lists a constant with the type the checker gave it" {
	root := temporary_directory("ms-search-test-")?
	write_file(
		lexical_path(root.clone()).join(["ms.toml"]).text,
		"[project]\nname = \"sample\"\nsource = \"./src\"\nentry = \"./src/main.ms\"\n"
	).wait()?
	create_directory(lexical_path(root.clone()).join(["src"]).text)?
	write_file(
		lexical_path(root.clone()).join(["src", "main.ms"]).text,
		"LIMIT := 7\n\nRATIO := 2.5\n\nfn main() Int {\n\treturn LIMIT\n}\n"
	).wait()?

	graph := load_project_with_tests(lexical_path(root.clone()).join(["ms.toml"]).text)?
	hir := check_project_hir_tests(graph.clone())
	model := map_project(graph.clone(), hir.clone(), root.clone())
	limit := project_matches(
		graph.clone(), hir.clone(), model.clone(), root.clone(), "LIMIT"
	)
	ratio := project_matches(graph, hir, model, root.clone(), "RATIO")
	void remove(root, true)
	expect_equal(limit.length(), 1)?
	expect_equal(limit[0].signature, "LIMIT Int")?
	expect_equal(ratio[0].signature, "RATIO Float")?
}

test "lists an alias with the type it names" {
	root := temporary_directory("ms-search-alias-test-")?
	write_file(
		lexical_path(root.clone()).join(["ms.toml"]).text,
		"[project]\nname = \"sample\"\nsource = \"./src\"\nentry = \"./src/main.ms\"\n"
	).wait()?
	create_directory(lexical_path(root.clone()).join(["src"]).text)?
	write_file(
		lexical_path(root.clone()).join(["src", "main.ms"]).text,
		"type Id = Int\n\ntype Rows = List[Id]\n\nfn main() Id {\n\treturn 1\n}\n"
	).wait()?

	graph := load_project_with_tests(lexical_path(root.clone()).join(["ms.toml"]).text)?
	hir := check_project_hir_tests(graph.clone())
	model := map_project(graph.clone(), hir.clone(), root.clone())
	id := project_matches(graph.clone(), hir.clone(), model.clone(), root.clone(), "Id")
	rows := project_matches(graph, hir, model, root.clone(), "Rows")
	void remove(root, true)
	expect_equal(id[0].signature, "Id Int")?
	expect_equal(rows[0].signature, "Rows List[Int]")?
}
