// ms: allow_effect std.fs.read

// Parses `ms.toml` project and `[workspace]` manifests.
import (
	TomlValue, parse from "@std/data/toml.ms",
	canonicalize, exists, read_file from "@std/os/fs.ms",
	dirname, join, normalize from "@std/os/path.ms",
)

export type Manifest {
	manifest_path, root_dir, name, source, entry String
	effects List[String]
	deps Map[String, String]
	workspace_members List[String]
	is_workspace Bool
}

fn as_str(v TomlValue?) String? {
	if v == null { return null }

	match v {
		TomlValue.StringValue(s) => return s.clone()
		_ => return null
	}
}

fn as_table(v TomlValue?) Map[String, TomlValue]? {
	if v == null { return null }

	match v {
		TomlValue.TableValue(m) => return m.clone()
		_ => return null
	}
}

fn as_str_list(v TomlValue?) List[String] {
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

fn canon_path(path String) String => canonicalize(path).get_or(normalize(path))

export fn load_manifest(manifest_path String) Manifest! {
	canon := canon_path(manifest_path)
	root := dirname(canon)
	raw := read_file(canon).wait()?
	text := ok_or(raw.into_string(), Error(f"invalid UTF-8 in {canon}"))?
	top := ok_or(as_table(parse(text)?), Error("manifest root must be a TOML table"))?
	proj := as_table(top.get("project")) or Map[String, TomlValue]()
	var deps = Map[String, String]()

	for dep in (as_table(top.get("dependencies")) or Map[String, TomlValue]()).entries() {
		rel := as_str((as_table(dep.value) or Map[String, TomlValue]()).get("path"))
		if rel != null {
			deps.add(dep.key.clone(), canon_path(join([root.clone(), rel])))
		}
	}

	ws := as_table(top.get("workspace"))
	var members = List[String]()
	if ws != null {
		members = as_str_list(ws.get("members")).map(
			m => normalize(join([root.clone(), m.clone(), "ms.toml"]))
		)
	}
	return ok(
		Manifest(
			manifest_path: canon,
			root_dir: root,
			name: as_str(proj.get("name")) or "",
			source: as_str(proj.get("source")) or "src",
			entry: as_str(proj.get("entry")) or "src/main.ms",
			effects: as_str_list(proj.get("effects")),
			deps: deps,
			workspace_members: members,
			is_workspace: ws != null,
		)
	)
}

// Walks upward from `start_dir` to find the nearest enclosing `ms.toml`.
export fn find_enclosing_manifest(start_dir String) String? {
	var cur = canon_path(start_dir)

	for _step in 0..32 {
		candidate := join([cur.clone(), "ms.toml"])
		if exists(candidate).get_or(false) { return candidate }

		parent := dirname(cur)
		if parent == cur or parent.is_empty() { break }

		cur = parent
	}

	return null
}
