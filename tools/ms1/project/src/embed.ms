// ms: allow_effect std.fs.read

// Generates a Manuscript module for an `[embed]` directory declared in `ms.toml`.
// The generated module exports `files()`, returning an `EmbeddedTree` whose file
// payloads live in Base64 string literals decoded on demand by `msstd_embed_bytes`.
import (
	base64_encode from "@std/data/encoding.ms",
	list, read_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
)

MAX_FILE_BYTES Int := 16 * 1024 * 1024
MAX_TOTAL_BYTES Int := 64 * 1024 * 1024
DISPATCH_LEAF Int := 32

type FoundEntry {
	path, source String
	directory Bool
}

// Logical module path under the project root for an `[embed]` name such as `@assets`.
export fn embed_module_path(root, name &String) String {
	stripped := if name.starts_with("@") {
		name.slice(1, name.length())
	} else {
		name.clone()
	}
	return f"{root}/.ms-embed/{stripped}.ms"
}

fn walk_embed_dir(root, relative &String, var found &List[FoundEntry]) Void! {
	dir := if relative.is_empty() {
		root.clone()
	} else {
		lexical_path(root.clone()).join([relative.clone()]).text
	}
	entries := list(dir)?.sorted((a, b) => a.name.compare(b.name))

	for entry in entries {
		path := if relative.is_empty() {
			entry.name.clone()
		} else {
			f"{relative}/{entry.name}"
		}
		if entry.symlink {
			return error(Error(
				f"embedded {path} is a symbolic link; copy the file into the directory instead, since links are not followed"
			))
		}

		source := lexical_path(root.clone()).join([path.clone()]).text
		found.append(
			FoundEntry(
				path: path.clone(), source: source, directory: entry.directory
			)
		)
		if entry.directory {
			walk_embed_dir(root, path, found)?
		}
	}
}

fn check_embed_case(found &List[FoundEntry]) Void! {
	if found.length() < 2 { return ok() }

	var seen = Map[String, String]()

	for item in found {
		folded := item.path.lower()
		prev := seen.get(folded)
		if prev != null {
			return error(Error(
				f"embedded {item.path} and {prev} differ only by letter case; rename one so the program behaves the same on every filesystem"
			))
		}

		seen.add(folded, item.path.clone())
	}
}

fn escape_embed_path(text &String) String! {
	var out = List[String]()
	bs := text.view_bytes()

	for i in 0..bs.length().to_int_wrapping() {
		c := bs[i]
		if c < 32 or c == 127 {
			return error(
				Error(
					f"embedded name \"{text}\" has a control character; rename it"
				)
			)
		}

		if c == 34 or c == 92 {
			out.append("\\")
		}
		out.append(text.slice(i.to_uint64_wrapping(), (i + 1).to_uint64_wrapping()))
	}

	return ok(out.join(""))
}

fn emit_halves(var out &List[String], first, last, depth Int) Void {
	if last - first == 1 {
		for _i in 0..depth { out.append("    ") }
		out.append(f"return file_{first}()\n")
		return
	}

	middle := first + (last - first) / 2
	for _i in 0..depth { out.append("    ") }
	out.append(f"if index < {middle} \{\n")
	emit_halves(out, first, middle, depth + 1)
	for _i in 0..depth { out.append("    ") }
	out.append("}\n")
	emit_halves(out, middle, last, depth)
}

fn emit_load(var out &List[String], first, last Int) Void {
	middle := first + (last - first) / 2

	if last - first > DISPATCH_LEAF {
		emit_load(out, first, middle)
		emit_load(out, middle, last)
	}

	out.append(f"fn load_{first}_{last}(index Int) Bytes \{\n")

	if last - first > DISPATCH_LEAF {
		out.append(
			f"    if index < {middle} \{\n        return load_{first}_{middle}(index)\n    \}\n    return load_{middle}_{last}(index)\n\}\n\n"
		)
	} else {
		emit_halves(out, first, last, 1)
		out.append("}\n\n")
	}
}

export fn generate_embed_module(name, directory &String) String! {
	var found = List[FoundEntry]()
	walk_embed_dir(directory, "", found)?
	check_embed_case(found)?

	var loads = List[String]()
	var paths = List[String]()
	var dirs = List[String]()
	var file_count = 0
	var dir_count = 0
	var total_bytes = 0

	for item in found {
		escaped := escape_embed_path(item.path)?

		if item.directory {
			if dir_count > 0 { dirs.append("\\n") }
			dirs.append(escaped)
			dir_count += 1
		} else {
			data := read_file(item.source).wait()?
			too_big := data.length().to_int_wrapping() > MAX_FILE_BYTES
			total_bytes += data.length().to_int_wrapping()
			if too_big {
				return error(Error(
					f"embedded {item.path} is larger than 16 MiB; keep large data outside the program"
				))
			}
			if total_bytes > MAX_TOTAL_BYTES {
				return error(Error(
					f"embedded {name} holds more than 64 MiB; keep large data outside the program"
				))
			}

			loads.append(
				f"fn file_{file_count}() Bytes \{\n    return base64_decode(\""
			)
			loads.append(base64_encode(data))
			loads.append("\").get_or(Bytes())\n}\n\n")
			if file_count > 0 { paths.append("\\n") }
			paths.append(escaped)
			file_count += 1
		}
	}

	var out = List[String]()
	out.append(
		"import (\n\tBytes from \"@std/bytes.ms\",\n\tbase64_decode from \"@std/data/encoding.ms\",\n\tEmbeddedTree, embedded_tree from \"@std/os/tree.ms\",\n)\n"
	)
	out.append(loads.join(""))

	if file_count > 0 {
		emit_load(out, 0, file_count)
		out.append(
			f"fn load(index Int) Bytes \{\n    return load_0_{file_count}(index)\n\}\n"
		)
	} else {
		out.append("fn load(index Int) Bytes {\n    return Bytes()\n}\n")
	}

	out.append(
		"\nexport fn files() EmbeddedTree {\n    var indexes = Map[String, Int]()\n    var directories = Set[String]()\n    directories.add(\"\")\n"
	)

	if file_count > 0 {
		out.append("    var number = 0\n    for path in \"")
		out.append(paths.join(""))
		out.append(
			"\".split(\"\\n\") {\n        indexes.add(path, number)\n        number += 1\n    }\n"
		)
	}

	if dir_count > 0 {
		out.append("    for path in \"")
		out.append(dirs.join(""))
		out.append("\".split(\"\\n\") {\n        directories.add(path)\n    }\n")
	}

	out.append("    return embedded_tree(indexes, directories, load)\n}\n")
	return ok(out.join(""))
}
