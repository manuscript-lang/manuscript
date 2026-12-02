import (
	expect_equal from "@std/test/test.ms",

	json_pretty from "./json_out.ms",
	ModuleImports,
	ViewNode,
	modules_view,
	view_ascii,
	view_json,
	view_leaf,
	view_mermaid from "./view_tree.ms",
)

fn sample() List[ModuleImports] {
	return [
		ModuleImports("src/main.ms", ["./shapes.ms", "@std/test/test.ms"]),
		ModuleImports("src/shapes.ms", []),
	]
}

test "draws the modules view as an outline" {
	view := modules_view(sample(), "")
	expect_equal(
		view_ascii(view.root),
		"MODULES VIEW\n|- src/main.ms\n|  |- ./shapes.ms\n|  `- @std/test/test.ms\n`- src/shapes.ms\n",
	)?
}

test "names the module it cannot find" {
	view := modules_view(sample(), "src/nope.ms")
	expect_equal(
		view.error,
		"no module named src/nope.ms; use a project-relative path such as src/main.ms",
	)?
}

test "groups a run of standard calls into one uses line" {
	var root = view_leaf("main")
	root.kids.append(ViewNode(label: "print", kind: "external"))
	root.kids.append(ViewNode(label: "read_line", kind: "external"))
	root.kids.append(view_leaf("helper"))
	expect_equal(view_ascii(root), "main\n|- uses: print, read_line\n`- helper\n")?
}

test "writes the mermaid flowchart and the json tree" {
	view := modules_view([ModuleImports("a.ms", ["b.ms"])], "")
	expect_equal(
		view_mermaid(view.root),
		"flowchart TD\n    n0[\"MODULES VIEW\"]\n    n1[\"a.ms\"]\n    n2[\"b.ms\"]\n    n1 --> n2\n    n0 --> n1\n",
	)?

	json := json_pretty(view_json(view_leaf("x")))?
	expect_equal(
		json,
		"{\n  \"label\": \"x\",\n  \"kind\": \"\",\n  \"reference\": \"\",\n  \"file\": \"\",\n  \"line\": 0,\n  \"omitted\": 0,\n  \"children\": []\n}",
	)?
}
