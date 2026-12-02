// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// What the package commands read of an `ms.toml`: its `[project]` keys,
// `[dependencies]`,
// `[effects]` and `[workspace]`, validated as src/compiler/project/manifest.c does. The
// errors carry the message but not the line and column, which the TOML reader does not
// report.
import (
	Version from "@std/data/semver.ms",
	TomlValue, parse from "@std/data/toml.ms",
	canonicalize,
	create_directory,
	exists,
	read_file,
	remove,
	stat,
	temporary_directory,
	write_file from "@std/os/fs.ms",
	dirname, join from "@std/os/path.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	check_spec, is_hex from "./lock.ms",
	as_str, as_table from "./manifest.ms",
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

fn quote(text String) String => f"\"{text}\""

fn valid_alias(key String) Bool {
	if key.length() < 2 or not key.starts_with(
		"@"
	) { return false }

	bytes := key.view_bytes()

	for i in 1..bytes.length() {
		c := bytes.get(i).to_int()
		letter := (c >= 65 and c <= 90) or (c >= 97 and c <= 122) or c == 95
		digit := c >= 48 and c <= 57
		if not letter and not (i > 1 and digit) { return false }
	}

	return true
}

fn has_control(text String) Bool {
	bytes := text.view_bytes()

	for i in 0..bytes.length() {
		b := bytes.get(i).to_int()
		if b < 32 or b == 127 { return true }
	}

	return false
}

// The elements of a string list, or the message naming what it wants.
fn string_list(
	value TomlValue,
	noun,
	plural,
	example,
	sample String,
	spaces Bool,
) List[String]! {
	shape := f"{plural} are a list of strings: {example}"

	match value {
		TomlValue.ArrayValue(items) => {
			var out = List[String]()

			for item in items {
				text := as_str(item.clone())
				if text == null { return error(Error(shape)) }

				var bad = text.is_empty()
				bytes := text.view_bytes()

				for i in 0..bytes.length() {
					b := bytes.get(i).to_int()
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

				if out.contains(
					text
				) { return error(Error(f"{noun} {text} is listed twice; remove one")) }

				out.append(text.clone())
			}

			return ok(out)
		}
		_ => return error(Error(shape))
	}
}

fn fail(prefix String, why Error) Error => Error(f"{prefix}: {why.message}")

fn shaped(head, middle String) String => f"{head}{middle}{DEPENDENCY_SHAPE}"

fn read_git_source(fields Map[String, String], name String) Dependency! {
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
			name.clone(),
			url.clone(),
			SourceKind.Version,
			"",
			parse_requirement(version)?,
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
	root,
	name String,
	value TomlValue,
	var found List[Dependency],
	var paths Map[String, String],
) Void! {
	var fields = Map[String, String]()

	match value {
		TomlValue.TableValue(table) => {
			for field in table.entries() {
				text := as_str(field.value.clone())
				if text == null {
					return error(Error(shaped(field.key, " must be a string; ")))
				}

				known := (
					field.key == "url"
					or field.key == "tag"
					or field.key == "sha"
					or field.key == "version"
					or field.key == "path"
				)
				if not known {
					return error(
						Error(
							f"unknown field {field.key}; a dependency has url and one of version, tag or sha, or only path"
						)
					)
				}

				fields.add(field.key.clone(), text.clone())
			}
		}
		_ => return error(Error(shaped("a dependency is a table", "; ")))
	}

	path := fields.get("path")

	if path != null {
		if fields.length() != 1 or path.is_empty() {
			return error(Error("a path dependency has only path = \"../member\""))
		}

		target := canonicalize(join([root.clone(), path.clone()])).map_error(
			cause => Error(
				f"path {quote(path)} cannot be resolved: {cause.message}"
			)
		)?
		paths.add(name.clone(), target)
		return ok(void)
	}

	found.append(read_git_source(fields, name)?)
}

// Reads and validates the manifest at `file`.
export fn read_manifest(file String) PackageManifest! {
	root := canonicalize(dirname(file.clone())).map_error(
		cause => Error(f"lstat {dirname(file.clone())}: {cause.message}")
	)?
	raw := read_file(file.clone()).wait().map_error(
		cause => Error(f"open {file}: {cause.message}")
	)?
	var text = raw.into_string() or ""
	if text.starts_with("\u{FEFF}") {
		text = text.slice(3, text.length())
	}

	top := as_table(parse(text)?) or Map[String, TomlValue]()
	var manifest = PackageManifest(root.clone(), file.clone())
	var has_project = false

	for table in top.entries() {
		known := (
			table.key == "project"
			or table.key == "aliases"
			or table.key == "embed"
			or table.key == "dependencies"
			or table.key == "effects"
			or table.key == "workspace"
		)

		if not known {
			hint := if table.key == "package" {
				"rename it to [project] with name, source, and entry"
			} else {
				"ms.toml has no other tables"
			}
			return error(
				Error(
					f"unsupported manifest table [{table.key}]; ms.toml supports only [project], [workspace], [aliases], [embed], [dependencies] and [effects]: {hint}"
				)
			)
		}
	}

	project := as_table(top.get("project"))

	if project != null {
		has_project = not project.is_empty()

		for entry in project.entries() {
			text_value := as_str(entry.value.clone())

			if entry.key == "effects" {
				manifest.effects = string_list(
					entry.value.clone(),
					"effect",
					"effects",
					"[\"std.net.*\", \"std.fs.read\"]",
					"\"std.net.*\"",
					false,
				).map_error(why => fail("effects", why))?
				continue
			}

			known := (
				entry.key == "name"
				or entry.key == "source"
				or entry.key == "entry"
				or entry.key == "version"
			)
			if not known {
				return error(
					Error(
						f"unknown project key {entry.key}; [project] accepts name, source, entry, version, and effects"
					)
				)
			}
			if text_value == null {
				return error(
					Error(
						f"{entry.key} must be a string; write {entry.key} = \"...\""
					)
				)
			}
			if has_control(text_value) {
				return error(
					Error(
						f"manifest value for {entry.key} contains a NUL or control character; remove it"
					)
				)
			}

			if entry.key == "version" {
				manifest.version = parse_version(text_value).map_error(
					why => fail("version", why)
				)?
			} else if entry.key == "name" {
				manifest.name = text_value.clone()
			} else if entry.key == "source" {
				manifest.source = text_value.clone()
			} else {
				manifest.entry = text_value.clone()
			}
		}
	}

	embed := as_table(top.get("embed"))

	if embed != null {
		for entry in embed.entries() {
			if not valid_alias(entry.key) or entry.key == "@std" {
				return error(
					Error(
						f"invalid or reserved embed name {entry.key}; embed names look like @assets (start with @, letters/digits/underscore) and cannot be @std"
					)
				)
			}

			manifest.embeds.append(entry.key.clone())
		}
	}

	for entry in (as_table(top.get("dependencies")) or Map[String, TomlValue]()).entries() {
		if not valid_alias(entry.key) or entry.key == "@std" {
			return error(
				Error(
					f"invalid or reserved package name {entry.key}; names look like @pg (start with @, letters/digits/underscore) and cannot be @std"
				)
			)
		}

		read_dependency(
			root,
			entry.key,
			entry.value.clone(),
			manifest.dependencies,
			manifest.path_dependencies,
		).map_error(why => fail(f"dependency {entry.key}", why))?
	}

	manifest.dependencies = manifest.dependencies.sorted(
		(a, b) => a.name.compare(b.name)
	)

	for entry in (as_table(top.get("effects")) or Map[String, TomlValue]()).entries() {
		if not valid_alias(entry.key) or entry.key == "@std" {
			return error(
				Error(
					f"invalid or reserved package name {entry.key}; names look like @pg (start with @, letters/digits/underscore) and cannot be @std"
				)
			)
		}

		patterns := string_list(
			entry.value.clone(),
			"effect",
			"effects",
			"[\"std.net.*\", \"std.fs.read\"]",
			"\"std.net.*\"",
			false,
		).map_error(why => fail(entry.key, why))?
		is_dependency := (
			manifest.dependencies.any(known => known.name == entry.key)
			or manifest.path_dependencies.get(entry.key) != null
		)
		if not is_dependency {
			return error(
				Error(
					f"[effects] names {entry.key}, which is not under [dependencies]; remove it or add the dependency"
				)
			)
		}

		manifest.allowed_effects.append(AllowedEffects(entry.key.clone(), patterns))
	}

	manifest.allowed_effects = manifest.allowed_effects.sorted(
		(a, b) => a.name.compare(b.name)
	)

	workspace := as_table(top.get("workspace"))

	if workspace != null {
		manifest.is_workspace = true

		for entry in workspace.entries() {
			if entry.key != "members" {
				return error(
					Error(
						f"unknown workspace key {entry.key}; [workspace] accepts members"
					)
				)
			}

			manifest.members = string_list(
				entry.value.clone(),
				"member",
				"members",
				"[\"app\", \"libs/*\"]",
				"\"app\"",
				true,
			).map_error(why => fail("members", why))?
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
		return error(
			Error(
				f"[project] requires name and source; missing: {missing}, e.g. name = \"app\", source = \"src\" (add entry = \"src/main.ms\" for an executable)"
			)
		)
	}

	source := join([root.clone(), manifest.source.clone()])
	info := stat(source.clone())
	if info.is_error() or not info.get().is_directory() {
		return error(
			Error(
				f"project source must be an existing directory; {quote(source)} does not exist or is not a directory, so create it or fix source in [project]"
			)
		)
	}

	if not manifest.entry.is_empty() {
		entry := join([root.clone(), manifest.entry.clone()])
		if not entry.ends_with(".ms") {
			return error(
				Error(
					"entry requires .ms extension; set entry to a .ms file such as \"src/main.ms\""
				)
			)
		}
		if not exists(entry.clone()).get_or(false) {
			return error(
				Error(
					f"project entry must be an existing regular file; create {entry} or fix entry in [project]"
				)
			)
		}
	}

	return ok(manifest)
}

fn project_with(manifest String) String! {
	directory := temporary_directory("manifest-")?
	create_directory(join([directory.clone(), "src"]))?
	write_file(join([directory.clone(), "ms.toml"]), manifest).wait()?
	return ok(directory)
}

test "a manifest reads its git dependencies and effects" {
	directory := project_with(
		"[project]\nname = \"app\"\nsource = \"src\"\nversion = \"1.2.3\"\n\n[dependencies]\n\"@pg\" = { url = \"https://github.com/acme/pg.git\", version = \"1.0\" }\n\"@wire\" = { url = \"https://github.com/acme/wire.git\", tag = \"v2.0.0\" }\n\n[effects]\n\"@pg\" = [\"std.net.*\"]\n"
	)?
	manifest := read_manifest(join([directory.clone(), "ms.toml"]))?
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
	failure := read_manifest(join([directory.clone(), "ms.toml"]))
	expect_true(failure.is_error())?
	expect_true(
		failure.err().message.starts_with(
			"dependency @pg: name exactly one of version, tag and sha"
		)
	)?
	remove(directory, true)?
}
