import (
	canonicalize from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	expect_equal from "@std/test/test.ms",

	lint_project_effects, written_name from "./effects_project.ms",
	check_project_hir_tests from "@hir/check_project.ms",
	Package from "@project/attach.ms",
	load_project_with_tests from "@project/loader.ms",
	PackageManifest from "@project/package_manifest.ms",
)

// `line:column` of `offset` in `source`; a tab counts four columns.
fn placed(source &String, offset UInt32) String {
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
// ms: allow_effect std.system.read
fn reached(fixture &String) List[String]! {
	path := canonicalize(f"../../../tests/commands/check/{fixture}/input/main.ms")?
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
			"31:12 `call_native` reaches ffi: call_native -> native_probe; permit it with `// ms: allow_effect ffi`, move the call to the caller, or take a capability parameter",
		],
	)?
}

// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read
test "inserts the allow line above the declaration" {
	path := canonicalize("../../../tests/commands/check/lint-effects-fix/input/main.ms")?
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

// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read
test "blames the package manifest for an effect it does not declare" {
	path := canonicalize("../../../tests/commands/check/lint-effects-fix/input/main.ms")?
	graph := load_project_with_tests(path)?
	hir := check_project_hir_tests(graph)
	root := lexical_path(path).dirname().text
	package := Package(
		"example.com/acme/wire@v1", "example.com/acme/wire", "example.com/acme/wire#v1",
		root.clone(), PackageManifest(root.clone(), f"{root}/ms.toml"),
		Map[String, String](), false
	)
	capped := lint_project_effects(graph, hir, [package.clone()])
	expect_equal(capped.length(), 1)?
	expect_equal(
		capped[0]
		.finding
		.message
		.ends_with(
			"this package's ms.toml does not declare std.console.write, so add it under [effects] in the package manifest or remove the call"
		),
		true,
	)?
	expect_equal(capped[0].finding.has_fix, false)?

	var allowed = package.clone()
	allowed.manifest.effects = ["std.console.*"]

	// A declared effect lifts the cap; the ordinary rule still applies.
	open := lint_project_effects(graph, hir, [allowed])
	expect_equal(open.length(), 1)?
	expect_equal(open[0].finding.message.contains("package's ms.toml"), false)?
}

test "a written name drops the module prefix and the instance key but keeps the method" {
	expect_equal(written_name("m0__area"), "area")?
	expect_equal(written_name("m3__ReadStream__M12_5__next"), "ReadStream.next")?
	expect_equal(written_name("m0__keep__M3"), "keep")?
	expect_equal(written_name("m0__parse__Mode"), "parse.Mode")?
}
