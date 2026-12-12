// ms: allow_effect std.fs.read

// Parses `ms.toml` project and `[workspace]` manifests.
import (
	TomlValue, parse from "@std/data/toml.ms",
	canonicalize, exists, list, read_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	Os, os from "@std/os/system.ms",
)

export type Manifest {
	manifest_path, root_dir, name, source, entry String
	effects List[String]
	deps Map[String, String]
	workspace_members List[String]
	is_workspace Bool
	embeds Map[String, String] = Map[String, String]()
	// `[link] files`, then this OS's `[link.<os>] files`: canonical native files to link in order.
	link_files List[String] = []
}

export fn as_str(v &TomlValue?) String? {
	if v == null { return null }

	match v {
		TomlValue.StringValue(s) => return s.clone()
		_ => return null
	}
}

export fn as_table(v &TomlValue?) Map[String, TomlValue]? {
	if v == null { return null }

	match v {
		TomlValue.TableValue(m) => return m.clone()
		_ => return null
	}
}

fn as_str_list(v &TomlValue?) List[String] {
	var out = List[String]()
	if v == null { return out }

	match v {
		TomlValue.ArrayValue(items) => {
			for item in items {
				s := as_str(item)
				if s != null { out.append(s) }
			}
		}
		_ => void
	}

	return out
}

fn canon_path(
	path &String
) String => canonicalize(path).get_or(lexical_path(path).normalize().text)

// The member manifests one `members` entry names: a directory, or every subdirectory
// with an `ms.toml` for `dir/*`.
fn member_manifests(root, pattern &String) List[String] {
	if not pattern.ends_with("/*") {
		return [
			lexical_path(
				lexical_path(root.clone()).join(
					[pattern.clone(), "ms.toml"]
				).text
			).normalize().text
		]
	}

	parent := lexical_path(
		lexical_path(root.clone()).join(
			[pattern.slice(0, pattern.length() - 2)]
		).text
	).normalize().text
	var found = List[String]()

	for entry in (list(parent).get_or([])).sorted((a, b) => a.name.compare(b.name)) {
		candidate := lexical_path(parent.clone()).join(
			[entry.name.clone(), "ms.toml"]
		).text
		if entry.directory and exists(candidate).get_or(false) {
			found.append(candidate)
		}
	}

	return found
}

export fn load_manifest(manifest_path &String) Manifest! {
	canon := canon_path(manifest_path)
	root := lexical_path(canon).dirname().text
	raw := read_file(canon).wait()?
	text := ok_or(raw.decode_utf8(), Error(f"invalid UTF-8 in {canon}"))?
	top := ok_or(as_table(parse(text)?), Error("manifest root must be a TOML table"))?
	proj := as_table(top.get("project")) or Map[String, TomlValue]()
	var deps = Map[String, String]()

	for dep in (as_table(top.get("dependencies")) or Map[String, TomlValue]()).entries() {
		rel := as_str((as_table(dep.value) or Map[String, TomlValue]()).get("path"))
		if rel != null {
			deps.add(
				dep.key.clone(), canon_path(lexical_path(root.clone()).join([rel]).text)
			)
		}
	}

	for alias in (as_table(top.get("aliases")) or Map[String, TomlValue]()).entries() {
		rel := as_str(alias.value)
		if rel != null {
			deps.add(
				alias.key.clone(),
				canon_path(lexical_path(root.clone()).join([rel]).text)
			)
		}
	}

	var embeds = Map[String, String]()

	for emb in (as_table(top.get("embed")) or Map[String, TomlValue]()).entries() {
		rel := as_str(emb.value)
		if rel != null {
			embeds.add(
				emb.key.clone(), canon_path(lexical_path(root.clone()).join([rel]).text)
			)
		}
	}

	var link_files = List[String]()
	link := as_table(top.get("link")) or Map[String, TomlValue]()

	host := match os() {
		Os.Windows => "windows"
		Os.Macos => "macos"
		_ => "linux"
	}

	host_link := as_table(link.get(host)) or Map[String, TomlValue]()
	for rel in as_str_list(link.get("files")) {
		link_files.append(canon_path(lexical_path(root.clone()).join([rel]).text))
	}
	for rel in as_str_list(host_link.get("files")) {
		link_files.append(canon_path(lexical_path(root.clone()).join([rel]).text))
	}

	ws := as_table(top.get("workspace"))
	var members = List[String]()
	if ws != null {
		for pattern in as_str_list(ws.get("members")) {
			members.extend(member_manifests(root, pattern))
		}
	}
	return ok(Manifest(
		manifest_path: canon, root_dir: root, name: as_str(proj.get("name")) or "",
		source: as_str(proj.get("source")) or "src",
		entry: as_str(proj.get("entry")) or "src/main.ms",
		effects: as_str_list(proj.get("effects")), deps: deps, embeds: embeds,
		workspace_members: members, is_workspace: ws != null, link_files: link_files
	))
}

// Walks upward from `start_dir` to find the nearest enclosing `ms.toml`.
export fn find_enclosing_manifest(start_dir &String) String? {
	var cur = canon_path(start_dir)

	for _step in 0..32 {
		candidate := lexical_path(cur.clone()).join(["ms.toml"]).text
		if exists(candidate).get_or(false) { return candidate }

		parent := lexical_path(cur).dirname().text
		if parent == cur or parent.is_empty() { break }

		cur = parent
	}

	return null
}

// The native files the project that holds `file` (an `ms.toml`, a directory, or a
// source file) links in; empty without a manifest.
export fn project_link_files(file &String) List[String] {
	absolute := canon_path(file)
	candidate := if absolute.ends_with("ms.toml") {
		absolute
	} else {
		find_enclosing_manifest(lexical_path(absolute).dirname().text) or ""
	}
	if candidate.is_empty() { return [] }

	loaded := load_manifest(candidate)
	if loaded.is_error() { return [] }

	return loaded.get().link_files.clone()
}
