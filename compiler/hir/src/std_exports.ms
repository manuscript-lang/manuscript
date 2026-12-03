// ms: allow_effect std.fs.read

// Lazy index of public `@std/` module exports (port of
// src/compiler/check/std_exports.c).
import (
	Bytes from "@std/bytes.ms",
	DirectoryEntry, list, read_file from "@std/os/fs.ms",
	join from "@std/os/path.ms",
)

export type StdExportIndex {
	loaded Bool
	any_map Map[String, String]
	type_map Map[String, String]
	modules List[String]
	// The names each module exports, by module (`@std/os/env.ms`).
	exported Map[String, Set[String]] = Map[String, Set[String]]()
}

export fn std_export_index_new() StdExportIndex {
	return StdExportIndex(false, Map[String, String](), Map[String, String](), [])
}

fn collect_std_files(root, rel_dir String, var out List[String]) Void {
	full_dir := if rel_dir.is_empty() {
		root.clone()
	} else {
		join([root.clone(), rel_dir.clone()])
	}
	entries := list(full_dir).get_or(List[DirectoryEntry]())

	for entry in entries {
		name := entry.name.clone()
		if name == "internal" or name.starts_with(
			"."
		) { continue }

		rel := if rel_dir.is_empty() { name.clone() } else { f"{rel_dir}/{name}" }

		if entry.directory {
			collect_std_files(root, rel, out)
		} else if name.ends_with(".ms") and not name.ends_with("_test.ms") {
			out.append(rel)
		}
	}
}

fn is_ident_ch(b UInt8) Bool {
	return (
		(b >= 65 and b <= 90)
		or (b >= 97 and b <= 122)
		or (b >= 48 and b <= 57)
		or b == 95
	)
}

fn scan_ident_at(line String, start Int) String {
	bytes := line.view_bytes()
	n := bytes.length()
	var i = start
	while i < n and bytes.get(i) == 32 { i += 1 }

	s := i
	while i < n and is_ident_ch(bytes.get(i)) { i += 1 }
	if i <= s { return "" }

	return line.view(s, i).clone()
}

// Fast line-level scan of top-level `export` declarations in a `@std/` file.
fn scan_std_exports(var idx StdExportIndex, spec, src String) Void {
	bytes := src.view_bytes()
	n := bytes.length()
	var pos = 0

	while pos < n {
		var end = pos
		while end < n and bytes.get(
			end
		) != 10 { end += 1 }

		if end > pos and bytes.get(pos) == 101 {
			line := src.view(pos, end).clone()

			if line.starts_with("export ") {
				var rest_off = 7
				if line.starts_with(
					"export opaque "
				) { rest_off = 14 }
				if line.starts_with(
					"export extern "
				) { rest_off = 14 }

				rest := line.view(rest_off, line.length()).clone()
				var is_ty = false
				var name = ""

				if rest.starts_with("type ") {
					is_ty = true
					name = scan_ident_at(rest, 5)
				} else if rest.starts_with("enum ") {
					is_ty = true
					name = scan_ident_at(rest, 5)
				} else if rest.starts_with("interface ") {
					is_ty = true
					name = scan_ident_at(rest, 10)
				} else if rest.starts_with("fn ") {
					fn_rest := rest.view(3, rest.length()).clone()
					cand := scan_ident_at(fn_rest, 0)

					if (
						not cand.is_empty()
						and cand != "var"
						and cand != "move"
						and cand != "hold"
					) {
						after := cand.length()
						is_method := (
							after < fn_rest.length()
							and fn_rest.view_bytes().get(
								after
							) == 46
						)
						if not is_method { name = cand }
					}
				} else {
					cand := scan_ident_at(rest, 0)
					if not cand.is_empty() and rest.contains(
						":="
					) { name = cand }
				}

				if not name.is_empty() {
					if not idx.exported.contains(spec) {
						idx.exported[spec.clone()] = Set[String]()
					}
					idx.exported[spec].add(name.clone())
					if not idx.any_map.contains(name) {
						idx.any_map[name.clone()] = spec.clone()
					}
					if is_ty and not idx.type_map.contains(name) {
						idx.type_map[name.clone()] = spec.clone()
					}
				}
			}
		}

		pos = end + 1
	}
}

export fn ensure_std_exports(var idx StdExportIndex, stdlib_root String) Void {
	if idx.loaded { return }

	idx.loaded = true
	if stdlib_root.is_empty() { return }

	var files = List[String]()
	collect_std_files(stdlib_root, "", files)
	files.sort()

	for rel in files {
		// The implicit prelude is bundled under flat names: `core/core.ms` is
		// `@std/core.ms`.
		written := if rel.starts_with("core/") {
			rel.slice(5, rel.length())
		} else {
			rel.clone()
		}
		spec := f"@std/{written}"
		idx.modules.append(spec.clone())

		full := join([stdlib_root.clone(), rel.clone()])
		raw := read_file(full).wait().get_or(Bytes())
		src := raw.decode_utf8() or ""
		if src.is_empty() { continue }

		scan_std_exports(idx, spec, src)
	}
}
