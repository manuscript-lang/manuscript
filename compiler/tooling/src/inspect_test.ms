import (
	canonicalize from "@std/os/fs.ms",
	expect_equal from "@std/test/test.ms",

	inspect_document from "./inspect.ms",
	map_project from "./map_calls.ms",
	check_project_hir from "@hir/check_project.ms",
	load_project from "@project/loader.ms",
)

// The document of `tests/commands/map/inspect-single-file`: the C
// `ms map --view inspect` lists the same locals, entities, calls and statements under
// its checker's ids.
test "the inspect document lists locals, entities, calls and statements" {
	path := canonicalize("../../tests/commands/map/inspect-single-file/input/main.ms")?
	graph := load_project(path)?
	hir := check_project_hir(graph)
	root := path.slice(0, path.length() - "main.ms".length())
	model := map_project(graph, hir, root)
	doc := inspect_document(graph, hir, model, root)
	wanted := [
		"\"checker_id\": \"main.ms#local#double.x@10\"",
		"\"id\": \"main.ms#fn#double\"", "\"type\": \"fn(Int) Int\"",
		"\"id\": \"main.ms#fn#main\"",
		"\"reach\": [\n        \"std.console.write\"\n      ]",
		"\"id\": \"main.ms#call#58\"", "\"target\": \"@std/core.ms#fn#print\"",
		"\"owner\": \"main.ms#fn#main\"", "\"target\": \"main.ms#fn#double\"",
		"\"sha256\": \"9a7d46faae2ef13033c66a8d798d5ba0f1d2a0f1ded6d328aa721d339a3cb128\"",
		"\"format\": 2"
	]
	missing := wanted.filter(w => not doc.contains(w))
	expect_equal(missing, [])?
	expect_equal(doc.ends_with("}\n"), true)?
}

test "the build id does not change between runs" {
	path := canonicalize("../../tests/commands/map/inspect-single-file/input/main.ms")?
	graph := load_project(path)?
	hir := check_project_hir(graph)
	root := path.slice(0, path.length() - "main.ms".length())
	model := map_project(graph, hir, root)
	expect_equal(
		inspect_document(graph, hir, model, root),
		inspect_document(graph, hir, model, root),
	)?
}
