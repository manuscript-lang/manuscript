// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	create_directory, remove, temporary_directory, write_file from "@std/os/fs.ms",
	join from "@std/os/path.ms",
	expect_contains, expect_equal from "@std/test/test.ms",

	check_file_report, check_input_entry, render_input from "./check_file.ms",
)

test "a manifest error is reported at its line and column with that line shown" {
	root := temporary_directory("ms-check-")?
	create_directory(join([root.clone(), "src"]))?

	manifest := join([root.clone(), "ms.toml"])
	write_file(
		manifest.clone(),
		"[project]\nname = \"app\"\nsource = \"src\"\n  colour = \"red\"\n",
	).wait()?

	report := check_file_report(manifest, false, false)
	expect_equal(report.code, 1)?
	expect_contains(report.err, "ms.toml:4:3: resolution: unknown project key colour;")?
	expect_contains(report.err, "  colour = \"red\"")?
	void remove(root, true)
}

test "entry main signature validation rejects parameters and disallowed return types" {
	root := temporary_directory("ms-main-sig-")?
	p_args := join([root.clone(), "args.ms"])
	write_file(p_args.clone(), "export fn main(value Int) Int {\n\treturn value\n}\n").wait()?

	r_args := render_input(check_input_entry(p_args), false, false)
	expect_equal(r_args.code, 1)?
	expect_contains(
		r_args.err,
		"entry must declare fn main; main takes no parameters, so remove them (read program arguments through the standard cli module)",
	)?

	p_ret := join([root.clone(), "ret.ms"])
	write_file(p_ret.clone(), "export fn main() Float {\n\treturn 0.0\n}\n").wait()?

	r_ret := render_input(check_input_entry(p_ret), false, false)
	expect_equal(r_ret.code, 1)?
	expect_contains(
		r_ret.err,
		"entry must declare fn main; main returns Float, so return Void, Void! (an error prints and exits 1), Int?!, or an Int exit status",
	)?

	p_missing := join([root.clone(), "missing.ms"])
	write_file(p_missing.clone(), "fn helper() Int => 1\n").wait()?

	r_missing := render_input(check_input_entry(p_missing), false, false)
	expect_equal(r_missing.code, 1)?
	expect_contains(
		r_missing.err,
		"entry must declare fn main; no main function is declared, so add 'fn main() Void { ... }'",
	)?
	expect_equal(check_file_report(p_missing, false, false).code, 0)?
	void remove(root, true)
}
