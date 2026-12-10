import (
	canonicalize from "@std/os/fs.ms",
	expect_equal from "@std/test/test.ms",

	lint_project from "./lint_project.ms",
	check_project_hir_tests from "@hir/check_project.ms",
	load_project_with_tests from "@project/loader.ms",
)

// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read
// ms: allow_effect std.system.read
fn codes(fixture &String) List[String]! {
	path := canonicalize(f"../../../tests/commands/check/{fixture}/input/main.ms")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	return ok(lint_project(graph, hir)[0].findings.map(f => f.code.clone()))
}

test "merges the source, typed and effect findings in position order" {
	expect_equal(
		codes("lint-terse")?,
		[
			"MSL118", "MSL118", "MSL118", "MSL116", "MSL121", "MSL126", "MSL123",
			"MSL124", "MSL125", "MSL134", "MSL116", "MSL134", "MSL116", "MSL128",
			"MSL135", "MSL132", "MSL130", "MSL116", "MSL131", "MSL128"
		],
	)?
}
