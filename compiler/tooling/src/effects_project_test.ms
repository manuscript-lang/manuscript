import (
	canonicalize from "@std/os/fs.ms",
	expect_equal from "@std/test/test.ms",

	lint_project_effects from "./effects_project.ms",
	check_project_hir_tests from "@hir/check_project.ms",
	load_project_with_tests from "@project/loader.ms",
)

// `line:column` of `offset` in `source`; a tab counts four columns.
fn placed(source String, offset UInt32) String {
	bytes := source.to_bytes()
	var line = 1
	var column = 1

	for i in 0..offset.to_int() {
		if bytes[i] == 10 {
			line += 1
			column = 1
		} else if bytes[i] == 9 {
			column += 4
		} else {
			column += 1
		}
	}

	return f"{line}:{column}"
}

// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read
fn reached(fixture String) List[String]! {
	path := canonicalize(f"../../tests/commands/check/{fixture}/input/main.ms")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	return ok(
		lint_project_effects(graph, hir).map(
			f => f"{placed(graph.modules[f.module].source, f.finding.start)} {f.finding.message}"
		)
	)
}

test "reports the effects the call graph reaches where the C lint does" {
	found := reached("lint-effects-completeness")?
	expect_equal(
		found,
		[
			"12:12 `caller_uses_default` reaches std.console.write: caller_uses_default -> log_val -> print; permit it with `// ms: allow_effect std.console.write`, move the call to the caller, or take a capability parameter",
			"20:5 `Loud.equals` reaches std.console.write: Loud.equals -> print; permit it with `// ms: allow_effect std.console.write`, move the call to the caller, or take a capability parameter",
			"25:14 `compare_loud` reaches std.console.write: compare_loud -> Loud.equals -> print; permit it with `// ms: allow_effect std.console.write`, move the call to the caller, or take a capability parameter",
			"31:12 `call_native` reaches ffi: call_native -> native_probe; permit it with `// ms: allow_effect ffi`, move the call to the caller, or take a capability parameter"
		],
	)?
}

// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read
test "inserts the allow line above the declaration" {
	path := canonicalize("../../tests/commands/check/lint-effects-fix/input/main.ms")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	found := lint_project_effects(graph, hir)
	expect_equal(found.length(), 1)?

	fix := found[0].finding
	expect_equal(fix.has_fix, true)?
	expect_equal(fix.fix_start, 0)?
	expect_equal(fix.fix_end, 0)?
	expect_equal(fix.replacement, "// ms: allow_effect std.console.write\n")?
}
