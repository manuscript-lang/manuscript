// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.fs.delete

// What the package commands read of an `ms.toml`: its `[project]` keys,
// `[dependencies]`,
// `[effects]`, `[link]` and `[workspace]`, validated as src/compiler/project/manifest.c does. Each
// error starts with the line and column of the table header, key or value it is about,
// which `manifest_toml.ms` records while reading.
import (
	Version from "@std/data/semver.ms",
	canonicalize,
	create_directory,
	exists,
	read_file,
	remove,
	stat,
	temporary_directory,
	write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	check_spec, is_hex from "./lock.ms",
	Pos,
	TomlDocument,
	TomlEntry,
	TomlKind,
	error_at,
	parse_manifest,
	start_of_file from "./manifest_toml.ms",
	Requirement, parse_requirement, parse_version from "./semver.ms",
)

// Where a dependency comes from: a tag, a commit, or a semver requirement on the
// repository's tags.
export enum SourceKind {
	Tag
	Sha
	Version
}

// One git entry of `[dependencies]`: `@pg = { url = "...", version = "1.0" }`.
export type Dependency {
	name, url String
	kind SourceKind
	// The tag or the commit.
	reference String
	requirement Requirement? = null
}

// `[effects]`: the effects this project allows one dependency.
export type AllowedEffects {
	name String
	patterns List[String]
}

export type PackageManifest {
	// The canonical directory of the manifest, and its path.
	root, file String
	name, source, entry String = ""
	version Version? = null
	// `[project] effects`.
	effects List[String] = []
	embeds List[String] = []
	// Sorted by name.
	dependencies List[Dependency] = []
	// `{ path = "../util" }`: name and canonical member directory, sorted.
	path_dependencies Map[String, String] = Map[String, String]()
	allowed_effects List[AllowedEffects] = []
	is_workspace Bool = false
	// `[workspace] members`, as written.
	members List[String] = []
}

DEPENDENCY_SHAPE := "write { url = \"https://github.com/acme/pg.git\", version = \"1.0\" }, or tag = \"v1.0.0\" or sha = \"<40-digit commit>\" in place of version"

fn quote(text &String) String => f"\"{text}\""

fn valid_alias(key &String) Bool {
	if key.length() < 2 or not key.starts_with("@") { return false }

	bytes := key.view_bytes()

	for i in 1..bytes.length().to_int_wrapping() {
		c := bytes.get(i.to_uint64_wrapping()).to_int()
		letter := (c >= 65 and c <= 90) or (c >= 97 and c <= 122) or c == 95
		digit := c >= 48 and c <= 57
		if not letter and not (i > 1 and digit) { return false }
	}

	return true
}

fn has_control(text &String) Bool {
	bytes := text.view_bytes()

	for i in 0..bytes.length().to_int_wrapping() {
		b := bytes.get(i.to_uint64_wrapping()).to_int()
		if b < 32 or b == 127 { return true }
	}

	return false
}

// The elements of a string list, or the message naming what it wants.
fn string_list(
	entry &TomlEntry, noun, plural, example, sample &String, spaces Bool
) List[String]! {
	shape := f"{plural} are a list of strings: {example}"
	if entry.kind != TomlKind.Array { return error(Error(shape)) }

	var out = List[String]()

	for item in entry.fields {
		if not item.is_string { return error(Error(shape)) }

		text := item.text.clone()
		var bad = text.is_empty()
		bytes := text.view_bytes()

		for i in 0..bytes.length().to_int_wrapping() {
			b := bytes.get(i.to_uint64_wrapping()).to_int()
			if b < 32 or b == 127 or (not spaces and b == 32) { bad = true }
		}

		if bad {
			how := if spaces {
				"write one directory per string, such as"
			} else {
				"write one pattern per string, such as"
			}
			return error(Error(f"invalid {noun} {quote(text)}; {how} {sample}"))
		}

		if out.contains(text) {
			return error(Error(f"{noun} {text} is listed twice; remove one"))
		}

		out.append(text)
	}

	return ok(out)
}

// `prefix: why`, placed at `at`.
fn fail(at &Pos, prefix &String, why &Error) Error {
	return error_at(at, f"{prefix}: {why.message}")
}

// The entries under the table `name`, in document order.
fn entries_of(document &TomlDocument, name &String) List[TomlEntry] {
	return document.entries.filter(
		entry => entry.table >= 0 and document.tables[entry.table].name == name
	)
}

fn has_table(document &TomlDocument, name &String) Bool {
	return document.tables.any(table => table.name == name)
}

fn shaped(head, middle &String) String => f"{head}{middle}{DEPENDENCY_SHAPE}"

fn read_git_source(fields &Map[String, String], name &String) Dependency! {
	url := fields.get("url")
	if url == null { return error(Error(shaped("url is missing", "; "))) }

	named := (
		(if fields.get("version") != null { 1 } else { 0 })
		+ (if fields.get("tag") != null { 1 } else { 0 })
		+ (if fields.get("sha") != null { 1 } else { 0 })
	)
	if named != 1 {
		return error(Error(shaped("name exactly one of version, tag and sha", "; ")))
	}

	version := fields.get("version")
	tag := fields.get("tag")
	sha := fields.get("sha")
	var spec_tag = "v0.0.0"
	var found = Dependency(name.clone(), url.clone(), SourceKind.Tag, "")

	if version != null {
		found = Dependency(
			name.clone(), url.clone(), SourceKind.Version, "",
			parse_requirement(version)?
		)
	} else if tag != null {
		found = Dependency(name.clone(), url.clone(), SourceKind.Tag, tag.clone())
		spec_tag = tag.clone()
	} else if sha != null {
		if not is_hex(sha, 40) {
			return error(Error("sha must be the full 40-digit lowercase commit"))
		}

		found = Dependency(name.clone(), url.clone(), SourceKind.Sha, sha.clone())
		spec_tag = sha.clone()
	}

	// A requirement has no tag to check yet; a url is checked the same way as a pinned
	// spec.
	why := check_spec(f"{url}#{spec_tag}")
	if why != null { return error(Error(why)) }

	return ok(found)
}

fn read_dependency(
	root &String, entry &TomlEntry, var found &List[Dependency],
	var paths &Map[String, String]
) Void! {
	var fields = Map[String, String]()
	if entry.kind != TomlKind.Table {
		return error(Error(shaped("a dependency is a table", "; ")))
	}

	for field in entry.fields {
		if not field.is_string {
			return error(Error(shaped(field.key, " must be a string; ")))
		}

		known := (
			field.key == "url" or field.key == "tag" or field.key == "sha"
			or field.key == "version" or field.key == "path"
		)
		if not known {
			return error(Error(
				f"unknown field {field.key}; a dependency has url and one of version, tag or sha, or only path"
			))
		}

		fields.add(field.key.clone(), field.text.clone())
	}

	path := fields.get("path")

	if path != null {
		if fields.length() != 1 or path.is_empty() {
			return error(Error("a path dependency has only path = \"../member\""))
		}

		target := canonicalize(lexical_path(root.clone()).join([path.clone()]).text).map_error(
			cause => Error(
				f"path {quote(path)} cannot be resolved: {cause.message}"
			)
		)?
		paths.add(entry.key.clone(), target)
		return ok(void)
	}

	found.append(read_git_source(fields, entry.key)?)
}

// The error for a package name that cannot name a package, at its key.
fn invalid_package_name(entry &TomlEntry) Error {
	return error_at(
		entry.key_at,
		f"invalid or reserved package name {entry.key}; names look like @pg (start with @, letters/digits/underscore) and cannot be @std",
	)
}

// Reads and validates the manifest at `file`.
export fn read_manifest(file &String) PackageManifest! {
	root := canonicalize(lexical_path(file.clone()).dirname().text).map_error(
		cause => Error(
			f"lstat {lexical_path(file.clone()).dirname().text}: {cause.message}"
		)
	)?
	raw := read_file(file.clone()).wait().map_error(
		cause => Error(f"open {file}: {cause.message}")
	)?
	document := parse_manifest(raw.decode_utf8() or "")?
	var manifest = PackageManifest(root.clone(), file.clone())
	var has_project = false

	for entry in document.entries {
		if entry.table >= 0 { continue }
		return error(error_at(
			entry.key_at,
			f"invalid manifest assignment; {entry.key} is not a table, so put it under a [project] table header: ms.toml starts with [project] and name = \"app\" and source = \"src\" under it",
		))
	}

	for table in document.tables {
		known := (
			table.name == "project" or table.name == "aliases" or table.name == "embed"
			or table.name == "dependencies" or table.name == "effects"
			or table.name == "workspace" or table.name == "link"
			or table.name == "link.linux" or table.name == "link.macos"
			or table.name == "link.windows"
		)

		if not known {
			hint := if table.name == "package" {
				"rename it to [project] with name, source, and entry"
			} else {
				"ms.toml has no other tables"
			}
			return error(error_at(
				table.at,
				f"unsupported manifest table [{table.name}]; ms.toml supports only [project], [workspace], [aliases], [embed], [dependencies], [effects] and [link]: {hint}",
			))
		}
	}

	project := entries_of(document, "project")
	has_project = not project.is_empty()

	var project_at = start_of_file()
	for table in document.tables {
		if table.name == "project" { project_at = table.at.clone() }
	}

	var source_at = project_at.clone()
	var entry_at = project_at.clone()

	for entry in project {
		if entry.key == "effects" {
			manifest.effects = string_list(
				entry, "effect", "effects", "[\"std.net.*\", \"std.fs.read\"]",
				"\"std.net.*\"", false
			).map_error(why => fail(entry.value_at, "effects", why))?
			continue
		}

		known := (
			entry.key == "name" or entry.key == "source" or entry.key == "entry"
			or entry.key == "version"
		)
		if not known {
			return error(error_at(
				entry.key_at,
				f"unknown project key {entry.key}; [project] accepts name, source, entry, version, and effects",
			))
		}
		if not entry.is_string {
			return error(error_at(
				entry.value_at,
				f"{entry.key} must be a string; write {entry.key} = \"...\""
			))
		}
		if has_control(entry.text) {
			return error(error_at(
				entry.value_at,
				f"manifest value for {entry.key} contains a NUL or control character; remove it",
			))
		}

		if entry.key == "version" {
			manifest.version = parse_version(entry.text).map_error(
				why => fail(entry.value_at, "version", why)
			)?
		} else if entry.key == "name" {
			manifest.name = entry.text.clone()
		} else if entry.key == "source" {
			manifest.source = entry.text.clone()
			source_at = entry.value_at.clone()
		} else {
			manifest.entry = entry.text.clone()
			entry_at = entry.value_at.clone()
		}
	}

	for entry in entries_of(document, "embed") {
		if not valid_alias(entry.key) or entry.key == "@std" {
			return error(error_at(
				entry.key_at,
				f"invalid or reserved embed name {entry.key}; embed names look like @assets (start with @, letters/digits/underscore) and cannot be @std",
			))
		}

		manifest.embeds.append(entry.key.clone())
	}

	for entry in entries_of(document, "dependencies") {
		if not valid_alias(entry.key) or entry.key == "@std" {
			return error(invalid_package_name(entry))
		}

		read_dependency(root, entry, manifest.dependencies, manifest.path_dependencies).map_error(
			why => fail(entry.value_at, f"dependency {entry.key}", why)
		)?
	}

	manifest.dependencies = manifest.dependencies.sorted(
		(a, b) => a.name.compare(b.name)
	)

	for name in ["link", "link.linux", "link.macos", "link.windows"] {
		for entry in entries_of(document, name) {
			if entry.key != "files" {
				return error(error_at(
					entry.key_at,
					f"unknown link key {entry.key}; [link] and [link.linux], [link.macos], [link.windows] accept files",
				))
			}

			// Only the table of the OS being built for is read; every table is checked.
			void string_list(
				entry, "file", "files", "[\"native/libgreet.a\"]",
				"\"native/libgreet.a\"", true
			).map_error(why => fail(entry.value_at, "files", why))?
		}
	}

	for entry in entries_of(document, "effects") {
		if not valid_alias(entry.key) or entry.key == "@std" {
			return error(invalid_package_name(entry))
		}

		patterns := string_list(
			entry, "effect", "effects", "[\"std.net.*\", \"std.fs.read\"]",
			"\"std.net.*\"", false
		).map_error(why => fail(entry.value_at, entry.key, why))?
		is_dependency := (
			manifest.dependencies.any(known => known.name == entry.key)
			or manifest.path_dependencies.get(entry.key) != null
		)
		if not is_dependency {
			return error(error_at(
				entry.key_at,
				f"[effects] names {entry.key}, which is not under [dependencies]; remove it or add the dependency",
			))
		}

		manifest.allowed_effects.append(AllowedEffects(entry.key.clone(), patterns))
	}

	manifest.allowed_effects = manifest.allowed_effects.sorted(
		(a, b) => a.name.compare(b.name)
	)

	if has_table(document, "workspace") {
		manifest.is_workspace = true

		for entry in entries_of(document, "workspace") {
			if entry.key != "members" {
				return error(error_at(
					entry.key_at,
					f"unknown workspace key {entry.key}; [workspace] accepts members"
				))
			}

			manifest.members = string_list(
				entry, "member", "members", "[\"app\", \"libs/*\"]", "\"app\"", true
			).map_error(why => fail(entry.value_at, "members", why))?
		}
	}

	// A workspace root without [project] holds only [workspace] and needs no source of
	// its own.
	if manifest.is_workspace and not has_project { return ok(manifest) }

	if manifest.name.is_empty() or manifest.source.is_empty() {
		missing := if manifest.name.is_empty() and manifest.source.is_empty() {
			"name, source"
		} else if manifest.name.is_empty() {
			"name"
		} else {
			"source"
		}
		return error(error_at(
			project_at,
			f"[project] requires name and source; missing: {missing}, e.g. name = \"app\", source = \"src\" (add entry = \"src/main.ms\" for an executable)",
		))
	}

	source := lexical_path(root.clone()).join([manifest.source.clone()]).text
	info := stat(source.clone())
	if info.is_error() or not info.get().is_directory() {
		return error(error_at(
			source_at,
			f"project source must be an existing directory; {quote(source)} does not exist or is not a directory, so create it or fix source in [project]",
		))
	}

	if not manifest.entry.is_empty() {
		entry := lexical_path(root.clone()).join([manifest.entry.clone()]).text
		if not entry.ends_with(".ms") {
			return error(error_at(
				entry_at,
				"entry requires .ms extension; set entry to a .ms file such as \"src/main.ms\"",
			))
		}
		if not exists(entry.clone()).get_or(false) {
			return error(error_at(
				entry_at,
				f"project entry must be an existing regular file; create {entry} or fix entry in [project]",
			))
		}
	}

	return ok(manifest)
}

fn project_with(manifest &String) String! {
	directory := temporary_directory("manifest-")?
	create_directory(lexical_path(directory.clone()).join(["src"]).text)?
	write_file(lexical_path(directory.clone()).join(["ms.toml"]).text, manifest).wait()?
	return ok(directory)
}

test "a manifest reads its git dependencies and effects" {
	directory := project_with(
		"[project]\nname = \"app\"\nsource = \"src\"\nversion = \"1.2.3\"\n\n[dependencies]\n\"@pg\" = { url = \"https://github.com/acme/pg.git\", version = \"1.0\" }\n\"@wire\" = { url = \"https://github.com/acme/wire.git\", tag = \"v2.0.0\" }\n\n[effects]\n\"@pg\" = [\"std.net.*\"]\n"
	)?
	manifest := read_manifest(lexical_path(directory.clone()).join(["ms.toml"]).text)?
	expect_equal(manifest.name, "app")?
	expect_equal(manifest.dependencies.length(), 2)?
	expect_equal(manifest.dependencies[0].name, "@pg")?
	expect_true(manifest.dependencies[0].kind == SourceKind.Version)?
	expect_equal(manifest.dependencies[1].reference, "v2.0.0")?
	expect_equal(manifest.allowed_effects[0].patterns[0], "std.net.*")?
	expect_true(manifest.version != null)?
	remove(directory, true)?
}

test "a dependency that names two sources is rejected" {
	directory := project_with(
		"[project]\nname = \"app\"\nsource = \"src\"\n\n[dependencies]\n\"@pg\" = { url = \"https://github.com/acme/pg.git\", version = \"1.0\", tag = \"v1.0.0\" }\n"
	)?
	failure := read_manifest(lexical_path(directory.clone()).join(["ms.toml"]).text)
	expect_true(failure.is_error())?
	expect_true(
		failure.err().message.starts_with(
			"6:9: dependency @pg: name exactly one of version, tag and sha"
		)
	)?
	expect_equal(failure.err().details.get("line"), "6")?
	expect_equal(failure.err().details.get("column"), "9")?
	remove(directory, true)?
}

// The message of the error `manifest` fails with.
fn failure_of(manifest &String) String! {
	directory := project_with(manifest)?
	failure := read_manifest(lexical_path(directory.clone()).join(["ms.toml"]).text)
	remove(directory, true)?
	expect_true(failure.is_error())?
	return ok(failure.err().message.clone())
}

test "an unsupported table is reported at its header" {
	message := failure_of("[project]\nname = \"app\"\nsource = \"src\"\n\n[package]\n")?
	expect_true(message.starts_with("5:1: unsupported manifest table [package]; "))?
}

test "an unknown project key is reported at the key" {
	message := failure_of("[project]\nname = \"app\"\n  colour = \"red\"\n")?
	expect_true(message.starts_with("3:3: unknown project key colour; "))?
}

test "a project value of the wrong type is reported at the value" {
	message := failure_of("[project]\nname = 4\n")?
	expect_equal(message, "2:8: name must be a string; write name = \"...\"")?
}

test "an unknown link key is reported at the key" {
	message := failure_of(
		"[project]\nname = \"app\"\nsource = \"src\"\n\n[link.macos]\nframeworks = [\"Security\"]\n"
	)?
	expect_true(message.starts_with("6:1: unknown link key frameworks; "))?
}

test "link files must be a list of strings" {
	message := failure_of(
		"[project]\nname = \"app\"\nsource = \"src\"\n\n[link]\nfiles = \"native/libgreet.a\"\n"
	)?
	expect_true(message.starts_with("6:9: files: files are a list of strings"))?
}

test "a bad version names its line and column" {
	message := failure_of(
		"[project]\nname = \"app\"\nsource = \"src\"\nversion = \"one\"\n"
	)?
	expect_true(message.starts_with("4:11: version: "))?
}

test "a bad effect in a list is reported at the list" {
	message := failure_of(
		"[project]\nname = \"app\"\nsource = \"src\"\neffects = [\n  \"std net\",\n]\n"
	)?
	expect_true(message.starts_with("4:11: effects: invalid effect \"std net\""))?
}

test "a package name that is not an alias is reported at its key" {
	message := failure_of(
		"[project]\nname = \"app\"\nsource = \"src\"\n\n[dependencies]\npg = { path = \"x\" }\n"
	)?
	expect_true(message.starts_with("6:1: invalid or reserved package name pg; "))?
}

test "an effects entry without a dependency is reported at its key" {
	message := failure_of(
		"[project]\nname = \"app\"\nsource = \"src\"\n\n[effects]\n\"@pg\" = [\"std.net.*\"]\n"
	)?
	expect_true(message.starts_with("6:1: [effects] names @pg, which is not under"))?
}

test "an unknown workspace key is reported at its key" {
	message := failure_of("[workspace]\nmember = [\"a\"]\n")?
	expect_true(message.starts_with("2:1: unknown workspace key member; "))?
}

test "a missing name is reported at the project header" {
	message := failure_of("\n\n[project]\nsource = \"src\"\n")?
	expect_true(message.starts_with("3:1: [project] requires name and source; "))?
	expect_true(message.contains("missing: name"))?
}

test "a missing source directory is reported at the source value" {
	message := failure_of("[project]\nname = \"app\"\nsource = \"nowhere\"\n")?
	expect_true(
		message.starts_with(
			"3:10: project source must be an existing directory"
		)
	)?
}

test "a key before any table is reported at the key" {
	message := failure_of("name = \"app\"\n")?
	expect_true(
		message.starts_with(
			"1:1: invalid manifest assignment; name is not a table"
		)
	)?
}

test "a syntax error in the manifest is reported at its place" {
	message := failure_of("[project]\nname = \"app\nsource = \"src\"\n")?
	expect_equal(message, "2:8: invalid ms.toml: unterminated string")?
}
