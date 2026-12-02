// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	create_directory, remove, temporary_directory, write_file from "@std/os/fs.ms",
	join from "@std/os/path.ms",
	expect_contains, expect_equal from "@std/test/test.ms",

	check_file_report from "./check_file.ms",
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
