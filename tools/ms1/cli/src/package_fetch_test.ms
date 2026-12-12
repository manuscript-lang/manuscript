// ms: allow_effect std.env.write
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run

import (
	set_environment from "@std/os/env.ms",
	create_directory, remove, temporary_directory, write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	git_remote from "./package_fetch.ms",
	git_run from "./package_git.ms",
	is_hex from "@project/lock.ms",
)

fn commit(repository &String, args &List[String]) Void! {
	var full = ["-c", "user.name=t", "-c", "user.email=t@example.com"]
	full.extend(args.clone())
	void git_run(repository.clone(), "file", full)?
}

// A repository with one library at the tag v1.0.0.
fn make_repository(root &String) String! {
	repository := lexical_path(root.clone()).join(["pg"]).text
	create_directory(lexical_path(repository.clone()).join(["src"]).text, true)?
	write_file(
		lexical_path(repository.clone()).join(["ms.toml"]).text,
		"[project]\nname = \"pg\"\nsource = \"src\"\nversion = \"1.0.0\"\n"
	).wait()?
	write_file(
		lexical_path(repository.clone()).join(["src", "lib.ms"]).text,
		"export fn one() Int => 1\n"
	).wait()?
	commit(repository, ["init", "--quiet"])?
	commit(repository, ["add", "-A"])?
	commit(repository, ["commit", "--quiet", "-m", "one"])?
	commit(repository, ["tag", "v1.0.0"])?
	return ok(repository)
}

test "a tag is listed, fetched, hashed and stored in the cache" {
	root := temporary_directory("ms-fetch-")?
	set_environment("MS_PACKAGE_CACHE", lexical_path(root.clone()).join(["cache"]).text)?

	url := f"file://{make_repository(root.clone())?}"
	remote := git_remote()
	tags := (remote.tags)(url.clone())?
	expect_equal(tags, ["v1.0.0"])?

	fetched := (remote.fetch)(url.clone(), "v1.0.0", null, false)?
	expect_true(is_hex(fetched.entry.revision, 40))?
	expect_true(is_hex(fetched.entry.sha256, 64))?
	expect_equal(fetched.entry.spec, f"{url}#v1.0.0")?
	expect_equal(fetched.manifest.name, "pg")?

	again := (remote.fetch)(url.clone(), "v1.0.0", fetched.entry.clone(), false)?
	expect_equal(again.entry.sha256, fetched.entry.sha256)?
	expect_true((remote.fetch)(url.clone(), "v9.9.9", null, false).is_error())?
	set_environment("MS_PACKAGE_CACHE", null)?
	remove(root, true)?
}
