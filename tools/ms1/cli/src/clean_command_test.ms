// ms: allow_effect std.env.read
// ms: allow_effect std.env.write
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	environment, set_environment from "@std/os/env.ms",
	create_directory, remove, temporary_directory, write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	expect_equal from "@std/test/test.ms",

	resolve_cache_root from "./clean_command.ms",
)

test "MANUSCRIPT_CACHE_DIR overrides project and workspace .ms-cache roots" {
	prev := (
		environment().get_or(Map[String, String]()).get("MANUSCRIPT_CACHE_DIR") or ""
	)
	root := temporary_directory("ms-cache-root-")?
	create_directory(lexical_path(root.clone()).join(["src"]).text)?

	manifest := lexical_path(root.clone()).join(["ms.toml"]).text
	write_file(manifest.clone(), "[project]\nname = \"app\"\nsource = \"src\"\n").wait()?

	override := lexical_path(root.clone()).join(["shared-ci-cache"]).text
	set_environment("MANUSCRIPT_CACHE_DIR", override.clone())?
	expect_equal(
		resolve_cache_root(manifest.clone()), lexical_path(override).normalize().text
	)?
	set_environment("MANUSCRIPT_CACHE_DIR", "")?
	expect_equal(
		resolve_cache_root(manifest.clone()),
		lexical_path(lexical_path(root.clone()).normalize().text).join(
			[".ms-cache"]
		).text,
	)?
	void set_environment("MANUSCRIPT_CACHE_DIR", prev)
	void remove(root, true)
}
