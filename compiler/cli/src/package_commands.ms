// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.random.read

// `ms1 install`, `ms1 add` and `ms1 remove`: finding the project, installing into the lock, and
// editing the manifest around it (src/cli/package_commands.c).
import (
	Arg, Command, Flag, FlagKind, command from "@std/cli/command.ms",
	stderr, stdout from "@std/io/io.ms",
	working_directory from "@std/os/env.ms",
	exists, read_file, remove, write_file from "@std/os/fs.ms",
	dirname, join from "@std/os/path.ms",

	git_remote from "./package_fetch.ms",
	DependencyEdit,
	add_dependency,
	allow_effects,
	default_name,
	remove_dependency from "@project/edit.ms",
	lock_text, read_lock from "@project/lock.ms",
	SourceKind, read_manifest from "@project/package_manifest.ms",
	parse_requirement from "@project/semver.ms",
	ResolveRequest, Resolved, Root, resolve from "@project/solve.ms",
	find_workspace, member_manifest from "@project/workspace.ms",
)

NO_PROJECT := "no ms.toml here or above; run `ms init` first"

fn fail(name, message String) Int! {
	void stderr().write(f"ms {name}: {message}\n").get()
	return ok(1)
}

// The nearest ms.toml from the working directory.
fn find_project() String! {
	var directory = working_directory()?

	for _step in 0..256 {
		candidate := join([directory.clone(), "ms.toml"])
		if exists(candidate.clone()).get_or(
			false
		) { return ok(candidate) }

		parent := dirname(directory.clone())
		if parent.is_empty() or parent == directory { break }

		directory = parent
	}

	return error(Error(NO_PROJECT.clone()))
}

// The roots of a manifest: itself, or every member of the workspace that holds it, with
// the directory that holds the lock.
type Roots {
	roots List[Root]
	lock_root String
}

// `path` as written from the working directory, so errors name the file the way the
// person typed it.
fn shown_from_here(path String) String {
	here := working_directory().get_or("")
	prefix := if here.ends_with(
		"/"
	) { here.clone() } else { f"{here}/" }
	if here.is_empty() or not path.starts_with(
		prefix
	) { return path.clone() }

	return path.slice(prefix.length(), path.length())
}

fn read_roots(manifest String) Roots! {
	project := read_manifest(manifest.clone()).map_error(
		cause => Error(f"{shown_from_here(manifest)}:{cause.message}")
	)?
	workspace := find_workspace(manifest.clone())?
	if workspace == null {
		return ok(Roots([Root("the project", project.clone())], project.root.clone()))
	}

	var roots = List[Root]()
	for member in workspace.members {
		roots.append(
			Root(
				member.name.clone(),
				read_manifest(member_manifest(member.clone()))?,
			)
		)
	}
	return ok(Roots(roots, workspace.root.clone()))
}

fn write_lock(lock_root String, resolved Resolved) Void! {
	path := join([lock_root.clone(), "ms.lock"])

	if resolved.copies.is_empty() {
		void remove(path.clone())
		return
	}

	text := lock_text(resolved.copies.map(copy => copy.entry.clone()))
	current := read_file(path.clone()).wait()
	if current.is_ok() and current.get().decode_utf8() == text { return }

	write_file(path.clone(), text, true).wait().map_error(
		cause => Error(f"cannot write {path}; check that it is writable")
	)?
}

fn alias_of(resolved Resolved, id String) String {
	found := resolved.roots.find(root => root.id == id)
	if found == null { return id.clone() }

	return found.alias.clone()
}

fn print_copies(resolved Resolved) Void {
	for copy in resolved.copies {
		effects := if copy.manifest.effects.is_empty() {
			"none"
		} else {
			copy.manifest.effects.join(" ")
		}
		revision := copy.entry.revision.slice(0, 12)
		void (
			stdout()
			.write(
				f"{alias_of(resolved, copy.id)} {copy.entry.spec} {revision} (effects: {effects})\n"
			)
			.get()
		)
	}
}

// Resolves the manifest's dependencies against its lock, fetching what is missing, and
// writes the lock.
fn install_manifest(manifest String, update List[String]) Resolved! {
	found := read_roots(manifest)?
	old := read_lock(found.lock_root.clone())?
	resolved := resolve(
		ResolveRequest(found.roots.clone(), old, update.clone()),
		git_remote(),
	)?
	write_lock(found.lock_root, resolved.clone())?
	print_copies(resolved.clone())
	return ok(resolved)
}

type InstallOptions {
	update List[String]
	manifest String?
}

fn run_install(options InstallOptions) Int! {
	explicit := options.manifest.clone() or ""
	found := if explicit.is_empty() { find_project() } else { ok(explicit.clone()) }
	if found.is_error() { return fail("install", found.err().message.clone()) }

	done := install_manifest(found.get().clone(), options.update.clone())
	if done.is_error() { return fail("install", done.err().message.clone()) }

	return ok(0)
}

export fn install_command() Command {
	return command[InstallOptions](
		name: "install",
		about: "Fetch the dependencies in ms.toml into ms.lock",
		flags: [
			Flag(
				"update",
				FlagKind.List,
				help: "Pick the named package, such as @pg, again instead of keeping its locked revision",
			)
		],
		args: [
			Arg(
				"manifest",
				help: "The ms.toml (default: the nearest one)",
				required: false,
			)
		],
		run: options => run_install(options),
	)
}

// `ms add` and `ms remove` edit one project's `[dependencies]`, so they refuse a workspace
// root that has no `[project]` of its own.
fn reject_workspace_root(manifest, name String) Void! {
	project := read_manifest(manifest.clone())
	if project.is_ok() and project.get().is_workspace and project.get().name.is_empty() {
		return error(
			Error(
				f"{manifest} is a workspace root; run ms {name} inside a member directory"
			)
		)
	}
}

// Writes `text` to `path`.
fn write_text(path, text String) Void! {
	write_file(path.clone(), text.clone(), true).wait().map_error(
		cause => Error(f"cannot write {path}; check that it is writable")
	)?
}

// Edits the manifest with `change`, installs, and puts the manifest back when the
// install fails, so a dependency that cannot be installed is not left in.
fn edit_and_install(manifest, original, edited String) Resolved! {
	write_text(manifest, edited)?

	installed := install_manifest(manifest, [])

	if installed.is_error() {
		void write_text(manifest, original)
		return error(installed.err().clone())
	}

	return installed
}

type AddOptions {
	url String
	version, tag, sha, name String = ""
	allow Bool = false
}

fn check_requirement(text String) Void! {
	void parse_requirement(text)?
}

fn pin_of(options AddOptions) DependencyEdit! {
	named := [options.version.clone(), options.tag.clone(), options.sha.clone()].filter(
		pin => not pin.is_empty()
	)
	if named.length() > 1 {
		return error(Error("name exactly one of --version, --tag and --sha"))
	}
	if named.is_empty() {
		return error(
			Error(
				"name the version: --version <requirement>, --tag <tag> or --sha <full commit>"
			)
		)
	}

	given := default_name(options.url)
	if options.name.is_empty() and given == null {
		return error(
			Error(
				f"cannot make a package name from {options.url}; give one with --as @name"
			)
		)
	}

	name := if options.name.is_empty() { given or "" } else { options.name.clone() }

	if not options.version.is_empty() {
		check_requirement(options.version)?
		return ok(
			DependencyEdit(
				name,
				options.url.clone(),
				SourceKind.Version,
				options.version.clone(),
			)
		)
	}

	if not options.tag.is_empty() {
		return ok(
			DependencyEdit(
				name,
				options.url.clone(),
				SourceKind.Tag,
				options.tag.clone(),
			)
		)
	}

	return ok(
		DependencyEdit(
			name,
			options.url.clone(),
			SourceKind.Sha,
			options.sha.clone(),
		)
	)
}

// The effects the dependency `name` declares, or none.
fn declared_effects(resolved Resolved, name String) List[String] {
	root := resolved.roots.find(entry => entry.alias == name)
	if root == null { return [] }

	copy := resolved.copies.find(entry => entry.id == root.id)
	if copy == null { return [] }

	return copy.manifest.effects.clone()
}

// After a successful install: allow the effects the new dependency declares, or say how
// to.
fn handle_effects(
	manifest,
	edited,
	name String,
	effects List[String],
	allow Bool,
) Void! {
	if effects.is_empty() { return }

	listed := effects.map(effect => f"\"{effect}\"").join(", ")

	if not allow {
		void (
			stdout()
			.write(
				f"{name} declares effects. Allow them to build: add to [effects]\n  \"{name}\" = [{listed}]\nor run `ms add --allow` next time.\n"
			)
			.get()
		)
		return
	}

	write_text(manifest, allow_effects(edited, name, effects.clone())?)?
	void stdout().write(f"{name} is allowed {effects.join(" ")}\n").get()
}

fn add_to_project(options AddOptions) Void! {
	edit := pin_of(options)?
	manifest := find_project()?
	reject_workspace_root(manifest, "add")?

	original := (
		read_file(manifest.clone()).wait().map_error(
			cause => Error(
				f"cannot read {manifest}; check that it exists and is readable"
			)
		)?.decode_utf8()
		or ""
	)
	edited := add_dependency(original, edit.clone())?
	resolved := edit_and_install(manifest, original, edited)?
	handle_effects(
		manifest,
		edited,
		edit.name,
		declared_effects(resolved, edit.name),
		options.allow,
	)?
}

fn run_add(options AddOptions) Int! {
	done := add_to_project(options)
	if done.is_error() { return fail("add", done.err().message.clone()) }

	return ok(0)
}

export fn add_command() Command {
	return command[AddOptions](
		name: "add",
		about: "Add a dependency to ms.toml and install it",
		flags: [
			Flag("version", help: "A version requirement such as 1.2"),
			Flag("tag", help: "A tag"),
			Flag("sha", help: "A full 40-digit commit"),
			Flag(
				"as",
				help: "The package name, such as @pg (default: from the URL)",
			),
			Flag(
				"allow",
				FlagKind.Bool,
				help: "Allow the effects the dependency declares",
			),
		],
		args: [Arg("url", help: "The repository URL")],
		run: options => run_add(options),
	)
}

type RemoveOptions {
	name String
}

fn remove_from_project(name String) Void! {
	manifest := find_project()?
	reject_workspace_root(manifest, "remove")?

	original := (
		read_file(manifest.clone()).wait().map_error(
			cause => Error(
				f"cannot read {manifest}; check that it exists and is readable"
			)
		)?.decode_utf8()
		or ""
	)
	edited := remove_dependency(original, name)?
	void edit_and_install(manifest, original, edited)?
	void stdout().write(f"removed {name}\n").get()
}

fn run_remove(options RemoveOptions) Int! {
	done := remove_from_project(options.name)
	if done.is_error() { return fail("remove", done.err().message.clone()) }

	return ok(0)
}

export fn remove_command() Command {
	return command[RemoveOptions](
		name: "remove",
		about: "Remove a dependency from ms.toml and update ms.lock",
		args: [Arg("name", help: "The package name, such as @pg")],
		run: options => run_remove(options),
	)
}
