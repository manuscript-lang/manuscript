// ms: allow_effect std.env.write
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	set_environment from "@std/os/env.ms",
	create_directory,
	list,
	move,
	remove,
	temporary_directory,
	write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	expect_contains, expect_equal from "@std/test/test.ms",

	load_project from "./loader.ms",
	LockEntry, copy_id, hash_index, index_tree, lock_text from "./lock.ms",
)

URL := "file:///acme/pg"

// A cache holding one package `@pg` pinned at v1.0.0 and a project that imports it;
// returns the project's manifest.
fn project_with_package(root, library &String) String! {
	staging := lexical_path(root.clone()).join(["staging"]).text
	create_directory(lexical_path(staging.clone()).join(["src"]).text, true)?
	write_file(
		lexical_path(staging.clone()).join(["ms.toml"]).text,
		"[project]\nname = \"pg\"\nsource = \"src\"\nversion = \"1.0.0\"\n"
	).wait()?
	write_file(
		lexical_path(staging.clone()).join(["src", "lib.ms"]).text, library.clone()
	).wait()?

	index := index_tree(staging.clone())?
	hash := hash_index(index.clone())
	cache := lexical_path(root.clone()).join(["cache"]).text
	create_directory(cache.clone(), true)?
	move(staging, lexical_path(cache.clone()).join([hash.clone()]).text)?
	write_file(f"{lexical_path(cache.clone()).join([hash.clone()]).text}.index", index).wait()?
	set_environment("MS_PACKAGE_CACHE", cache)?

	project := lexical_path(root.clone()).join(["app"]).text
	create_directory(lexical_path(project.clone()).join(["src"]).text, true)?
	write_file(
		lexical_path(project.clone()).join(["ms.toml"]).text,
		f"[project]\nname = \"app\"\nsource = \"src\"\nentry = \"src/main.ms\"\n\n[dependencies]\n\"@pg\" = \{ url = \"{URL}\", tag = \"v1.0.0\" \}\n",
	).wait()?

	entry := LockEntry(
		copy_id(URL, "v1.0.0"), f"{URL}#v1.0.0",
		"0123456789012345678901234567890123456789", hash
	)
	write_file(lexical_path(project.clone()).join(["ms.lock"]).text, lock_text([entry])).wait()?
	write_file(
		lexical_path(project.clone()).join(["src", "main.ms"]).text,
		"import answer from \"@pg/lib.ms\"\n\nfn main() Int => answer()\n"
	).wait()?
	return ok(lexical_path(project).join(["ms.toml"]).text)
}

test "an import of a locked package finds the cached copy" {
	root := temporary_directory("ms-attach-")?
	manifest := project_with_package(root, "export fn answer() Int => 42\n")?
	graph := load_project(manifest)?
	expect_equal(graph.diags.length(), 0)?

	// The prelude's modules come with every program; the project is two files.
	expect_equal(graph.modules.filter(m => not m.is_stdlib).length(), 2)?
	void remove(root, true)
}

test "a package file that differs from the lock is rejected" {
	root := temporary_directory("ms-attach-")?
	manifest := project_with_package(root, "export fn answer() Int => 42\n")?
	cache := lexical_path(root.clone()).join(["cache"]).text
	for entry in list(cache.clone())? {
		if entry.directory {
			write_file(
				lexical_path(cache.clone()).join(
					[entry.name.clone(), "src", "lib.ms"]
				).text,
				"export fn answer() Int => 7\n",
				replace: true,
			).wait()?
		}
	}

	graph := load_project(manifest)?
	expect_equal(graph.problems.length(), 1)?
	expect_contains(graph.problems[0].message, "in the cache does not match ms.lock")?
	void remove(root, true)
}

test "a project without a lock entry is told to install" {
	root := temporary_directory("ms-attach-")?
	manifest := project_with_package(root, "export fn answer() Int => 42\n")?
	write_file(
		lexical_path(root.clone()).join(["app", "ms.lock"]).text, "", replace: true
	).wait()?

	graph := load_project(manifest)?
	expect_contains(graph.problems[0].message, "ms.lock has no copy of")?
	void remove(root, true)
}

test "a manifest error is placed at the entry it names" {
	root := temporary_directory("ms-attach-")?
	create_directory(lexical_path(root.clone()).join(["src"]).text)?

	manifest := lexical_path(root.clone()).join(["ms.toml"]).text
	write_file(
		manifest.clone(),
		"[project]\nname = \"app\"\nsource = \"src\"\n  colour = \"red\"\n"
	).wait()?

	graph := load_project(manifest)?
	expect_equal(graph.problems.length(), 1)?
	expect_equal(graph.problems[0].offset, 40)?
	expect_equal(
		graph.problems[0].message,
		"unknown project key colour; [project] accepts name, source, entry, version, and effects",
	)?
	void remove(root, true)
}
