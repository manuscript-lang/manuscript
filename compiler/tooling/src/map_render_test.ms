import (
	canonicalize, read_file from "@std/os/fs.ms",
	dirname from "@std/os/path.ms",
	expect_equal from "@std/test/test.ms",

	map_project from "./map_calls.ms",
	canonical_view, map_render from "./map_render.ms",
	check_project_hir_tests from "@hir/check_project.ms",
	load_project_with_tests from "@project/loader.ms",
)

FIXTURES String := "../../tests/commands/map"

// One conformance fixture of `ms map`: the project is rendered and compared with the
// recorded output.
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
fn check_fixture(
	name,
	view String,
	depth Int = 0,
	json Bool = false,
	entity String = "",
) Void! {
	root := canonicalize(f"{FIXTURES}/{name}/input/ms.toml")?
	graph := load_project_with_tests(root)?
	hir := check_project_hir_tests(graph)
	model := map_project(graph, hir, dirname(root))
	out := map_render(model, view, entity, depth, "ascii", json)
	expected := (
		read_file(f"{FIXTURES}/{name}/expected/stdout").wait()?.decode_utf8()
		or ""
	)
	expect_equal(out.text, expected)?
}

test "renders the modules, types, effects and errors views as the recorded fixtures" {
	check_fixture("diagram-modules", "modules")?
	check_fixture("diagram-types", "types")?
	check_fixture("diagram-effects", "effects")?
	check_fixture("diagram-errors", "errors")?
	check_fixture("diagram-overview", "overview")?
	check_fixture("diagram-world", "world")?
}

test "renders the ownership view as the recorded fixtures" {
	check_fixture("diagram-ownership", "ownership")?
	check_fixture("diagram-ownership-vars", "ownership", 2)?
	check_fixture("diagram-ownership-json", "ownership", 2, true)?
}

test "renders the flow, scope and tasks views as the recorded fixtures" {
	check_fixture("diagram-flow", "flow", entity: "parse_total")?
	check_fixture("diagram-scope", "scope", entity: "parse_total")?
	check_fixture("diagram-tasks", "tasks", entity: "main")?
	check_fixture("diagram-flow-rich", "flow", 2, entity: "main")?
	check_fixture("diagram-scope-rich", "scope", 2, entity: "main")?
}

test "a view alias names the view it stands for" {
	expect_equal(canonical_view("class"), "types")?
	expect_equal(canonical_view("mutability"), "ownership")?
	expect_equal(canonical_view("calls"), "calls")?
}
