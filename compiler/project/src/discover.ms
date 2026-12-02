// ms: allow_effect std.fs.read

// The test and source modules of a project, found by walking its directories. Parity
// with src/compiler/project/discover.c: hidden, vendor, node_modules and nested-project
// directories are skipped, directory symlinks are never followed, and the files come
// back as absolute paths in byte order, each once.
import (
	exists, list from "@std/os/fs.ms",
	join, normalize from "@std/os/path.ms",
)

fn is_test_name(name String) Bool {
	return (
		name == "test.ms"
		or name.ends_with("_test.ms")
		or name == "bench.ms"
		or name.ends_with("_bench.ms")
	)
}

fn skips_name(name String) Bool {
	return name.starts_with(".") or name == "vendor" or name == "node_modules"
}

fn is_nested_project(dir String) Bool {
	return exists(join([dir.clone(), "ms.toml"])).get_or(false)
}

// Collects the files below `dir`: every `.ms` file when `all`, else only test and
// benchmark files. The scan root, and the project root, are always entered; with
// `include_source` the source directory is left to its own full scan.
fn scan(
	dir,
	root,
	source String,
	include_source,
	all,
	first Bool,
	var found List[String],
) Void! {
	entries := list(dir)?

	for entry in entries.sorted((a, b) => a.name.compare(b.name)) {
		path := join([dir.clone(), entry.name.clone()])

		if entry.directory {
			if entry.symlink { continue }
			if include_source and not all and path == source { continue }
			if path != root and (skips_name(entry.name) or is_nested_project(path)) { continue }

			scan(path, root, source, include_source, all, false, found)?
		} else if (all and entry.name.ends_with(".ms")) or is_test_name(entry.name) {
			found.append(path)
		}
	}
}

// The files of the project at `root` whose sources live in `source`: all `.ms` files
// below `source` and the test files below `root`; with `include_source` false, only the
// files below `root` by the same rule as a directory scan.
export fn discover_files(root, source String, include_source Bool) List[String]! {
	var found = List[String]()
	start := normalize(root)
	src := normalize(source)
	if include_source { scan(src, start, src, include_source, true, true, found)? }

	// A project whose sources are its root has nothing more for the test scan to find.
	if not (include_source and src == start) {
		scan(start, start, src, include_source, false, true, found)?
	}
	return ok(found.sorted((a, b) => a.compare(b)))
}
