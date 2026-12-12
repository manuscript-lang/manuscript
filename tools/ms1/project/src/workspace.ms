// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// Workspaces: a root `ms.toml` with `[workspace] members` names directories that each
// hold a project. Members import one another through `{ path = "../util" }`
// dependencies and share the root's `ms.lock`.
import (
	canonicalize,
	create_directory,
	exists,
	list,
	remove,
	temporary_directory,
	write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	PackageManifest, read_manifest from "./package_manifest.ms",
)

export type Member {
	// `[project] name`, unique in the workspace.
	name String
	// The canonical directory holding the member's ms.toml.
	root String
}

// A workspace root and the members it lists, the root's own project first when it has
// one.
export type Workspace {
	// The canonical directory holding the root ms.toml and ms.lock.
	root String
	members List[Member] = []
}

fn quote(text &String) String => f"\"{text}\""

// Whether `dir` is `root` or below it.
fn within(root, dir &String) Bool {
	if not dir.starts_with(root) { return false }
	return (
		dir.length() == root.length()
		or dir.slice(root.length(), root.length() + 1) == "/" or root.ends_with("/")
	)
}

// `dir` relative to `root`, or `dir` itself for the root.
fn relative_or(root, dir &String) String {
	if dir == root or not within(root, dir) { return dir.clone() }

	rest := dir.slice(root.length(), dir.length())
	return if rest.starts_with("/") {
		rest.slice(1, rest.length())
	} else {
		rest.clone()
	}
}

fn member_error(pattern, why &String) Error {
	return Error(
		f"workspace member {quote(pattern)} {why}; write a directory below the workspace root such as \"app\" or \"libs/*\""
	)
}

fn escapes(path &String) Bool {
	return (
		lexical_path(path).normalize().text.starts_with("..") or path.starts_with("/")
	)
}

// The child directories of `parent` holding an ms.toml, canonical, sorted; hidden ones
// are never members.
fn wildcard_members(root, parent &String) List[String]! {
	var found = List[String]()
	entries := list(parent.clone()).map_error(
		cause => Error(f"read directory {parent}: {cause.message}")
	)?

	for entry in entries.sorted((a, b) => a.name.compare(b.name)) {
		if entry.name.is_empty() or entry.name.starts_with(".") { continue }

		path := lexical_path(parent.clone()).join([entry.name.clone()]).text
		if not exists(lexical_path(path.clone()).join(["ms.toml"]).text).get_or(false) {
			continue
		}

		real := canonicalize(path.clone()).map_error(
			cause => Error(f"lstat {path}: {cause.message}")
		)?
		if within(root, real) { found.append(real) }
	}

	return ok(found.sorted((a, b) => a.compare(b)))
}

// The directories one member pattern names.
fn expand_member(root, pattern &String) List[String]! {
	wildcard := pattern.ends_with("/*")
	base := if wildcard {
		pattern.slice(0, pattern.length() - 2)
	} else {
		pattern.clone()
	}
	if base.is_empty() or escapes(base) or base.contains("*") {
		return error(
			member_error(
				pattern, "is not a relative directory inside the workspace"
			)
		)
	}

	parent := canonicalize(lexical_path(root.clone()).join([base]).text).map_error(
		cause => member_error(pattern, "does not exist")
	)?
	if not within(root, parent) {
		return error(member_error(pattern, "leaves the workspace root"))
	}
	if not wildcard { return ok([parent]) }

	return wildcard_members(root, parent)
}

// Reads one member's manifest and checks what a member must be.
fn read_member(root, dir &String, seen &List[Member]) PackageManifest! {
	shown := relative_or(root, dir)
	project := read_manifest(lexical_path(dir.clone()).join(["ms.toml"]).text).map_error(
		cause => Error(f"workspace member {shown}: {cause.message}")
	)?
	if (
		dir != root
		and exists(lexical_path(dir.clone()).join(["ms.lock"]).text).get_or(false)
	) {
		return error(Error(
			f"workspace member {shown} has its own ms.lock, which is never read; the workspace keeps one ms.lock at {root}, so delete the member's"
		))
	}
	if project.name.is_empty() {
		return error(Error(
			f"workspace member {shown} has no [project]; a member is a project with a name and source"
		))
	}

	for member in seen {
		if member.name == project.name {
			return error(Error(
				f"workspace members {relative_or(root, member.root)} and {shown} are both named {quote(project.name)}; rename one in [project]"
			))
		}
	}
	return ok(project)
}

// Expands and checks the members of a parsed workspace root.
fn read_workspace(root_project &PackageManifest) Workspace! {
	root := root_project.root.clone()
	var dirs = List[String]()

	// The root's own project, when it has one, is a member.
	if not root_project.name.is_empty() {
		dirs.append(root.clone())
	}
	for pattern in root_project.members {
		dirs.extend(expand_member(root, pattern)?)
	}
	if dirs.is_empty() {
		return error(Error(
			"workspace lists no members; name each member directory under [workspace], such as members = [\"app\", \"libs/*\"]"
		))
	}

	var out = Workspace(root.clone())

	for dir in dirs {
		if out.members.any(member => member.root == dir) { continue }

		project := read_member(root, dir, out.members.clone())?
		out.members.append(Member(project.name.clone(), dir.clone()))
	}

	return ok(out)
}

// The member whose directory is `dir`, or null.
export fn member_at(workspace &Workspace, dir &String) Member? {
	for member in workspace.members {
		if member.root == dir { return member.clone() }
	}
	return null
}

// The manifest file of `member`.
export fn member_manifest(
	member &Member
) String => lexical_path(member.root.clone()).join(["ms.toml"]).text

// The workspace that contains the project whose `ms.toml` is `manifest`: the manifest
// itself when it has [workspace], else the nearest ancestor manifest that lists this
// directory. Null for a project outside any workspace.
export fn find_workspace(manifest &String) Workspace?! {
	here := canonicalize(lexical_path(manifest.clone()).dirname().text).map_error(
		cause => Error(
			f"lstat {lexical_path(manifest.clone()).dirname().text}: {cause.message}"
		)
	)?
	var dir = here.clone()

	for _step in 0..64 {
		candidate := lexical_path(dir.clone()).join(["ms.toml"]).text

		// A broken or unrelated ancestor manifest is not a workspace; its own errors
		// surface when it is the project.
		root := if exists(candidate.clone()).get_or(false) {
			read_manifest(candidate.clone())
		} else {
			error(Error("no manifest"))
		}

		if root.is_ok() and root.get().is_workspace {
			workspace := read_workspace(root.get())?
			mine := dir == here or member_at(workspace.clone(), here.clone()) != null
			return ok(if mine { workspace } else { null })
		}

		parent := lexical_path(dir.clone()).dirname().text
		if parent.is_empty() or parent == dir { return ok(null) }

		dir = parent
	}

	return ok(null)
}

fn write_project(directory, name, extra &String) Void! {
	create_directory(lexical_path(directory.clone()).join(["src"]).text, true)?
	write_file(
		lexical_path(directory.clone()).join(["ms.toml"]).text,
		f"[project]\nname = \"{name}\"\nsource = \"src\"\n{extra}"
	).wait()?
}

test "a member finds the workspace that lists it" {
	root := temporary_directory("workspace-")?
	create_directory(lexical_path(root.clone()).join(["libs"]).text)?
	write_file(
		lexical_path(root.clone()).join(["ms.toml"]).text,
		"[workspace]\nmembers = [\"app\", \"libs/*\"]\n"
	).wait()?
	write_project(lexical_path(root.clone()).join(["app"]).text, "app", "")?
	write_project(lexical_path(root.clone()).join(["libs", "util"]).text, "util", "")?
	write_project(lexical_path(root.clone()).join(["libs", "wire"]).text, "wire", "")?

	found := find_workspace(
		lexical_path(root.clone()).join(["libs", "wire", "ms.toml"]).text
	)?
	if found == null { return error(Error("no workspace")) }

	expect_equal(found.members.length(), 3)?
	expect_equal(found.members[0].name, "app")?
	expect_equal(found.members[2].name, "wire")?

	alone := temporary_directory("alone-")?
	write_project(alone.clone(), "alone", "")?
	expect_true(
		find_workspace(
			lexical_path(alone.clone()).join(["ms.toml"]).text
		)? == null
	)?
	remove(root, true)?
	remove(alone, true)?
}

test "two members with one name are rejected" {
	root := temporary_directory("workspace-")?
	write_file(
		lexical_path(root.clone()).join(["ms.toml"]).text,
		"[workspace]\nmembers = [\"a\", \"b\"]\n"
	).wait()?
	write_project(lexical_path(root.clone()).join(["a"]).text, "same", "")?
	write_project(lexical_path(root.clone()).join(["b"]).text, "same", "")?

	failure := find_workspace(lexical_path(root.clone()).join(["a", "ms.toml"]).text)
	expect_true(failure.is_error())?
	expect_true(failure.err().message.contains("are both named \"same\""))?
	remove(root, true)?
}
