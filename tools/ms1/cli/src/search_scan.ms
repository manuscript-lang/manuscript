// ms: allow_effect std.system.read
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

// The project symbols `ms1 search` finds below the working directory: the nearest
// manifest's project (a workspace stands for its members), then every other `.ms` file
// below its directory, each checked on its own (src/cli/search_project.c). A source
// that cannot be loaded yields nothing.
import (
	list from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",

	load_checked from "./check_file.ms",
	find_enclosing_manifest from "@project/manifest.ms",
	map_project from "@tooling/map_calls.ms",
	ProjectMatch, project_matches from "@tooling/search_project.ms",
)

// Whether the walk goes into the directory `name`.
fn is_searched(name &String) Bool {
	return not name.starts_with(".") and name != "node_modules" and name != "vendor"
}

// The `.ms` files below `dir`, directories in name order.
fn source_files(dir &String, var out &List[String]) Void {
	listed := list(dir.clone())
	if listed.is_error() { return }

	for entry in listed.get().sorted((a, b) => a.name.compare(b.name)) {
		if entry.name.starts_with(".") { continue }

		path := lexical_path(dir.clone()).join([entry.name.clone()]).text

		if entry.directory {
			if is_searched(entry.name) { source_files(path, out) }
		} else if entry.name.ends_with(".ms") {
			out.append(path)
		}
	}
}

// The matches of one checked input, and the files its modules cover.
type Found {
	matches List[ProjectMatch] = []
	covered List[String] = []
}

fn search_input(file, cwd, query &String, tests Bool) Found {
	loaded := load_checked(file, tests)
	if loaded.is_error() { return Found() }

	project := loaded.get()
	model := map_project(project.graph.clone(), project.hir.clone(), cwd)
	return Found(
		project_matches(project.graph.clone(), project.hir.clone(), model, cwd, query),
		project.graph.modules.map(m => m.path.clone())
	)
}

fn compare_match(a, b &ProjectMatch) Int {
	if a.rank != b.rank { return a.rank - b.rank }

	by_name := a.name.compare(b.name)
	if by_name != 0 { return by_name }
	if a.kind_number != b.kind_number { return a.kind_number - b.kind_number }

	by_path := a.path.compare(b.path)
	if by_path != 0 { return by_path }
	if a.line != b.line { return a.line - b.line }

	return a.column - b.column
}

fn same_place(a, b &ProjectMatch) Bool {
	return (
		a.path == b.path and a.line == b.line and a.column == b.column
		and a.name == b.name
	)
}

// Every project symbol below `cwd` that fits `query`, best first, each place once.
export fn scan_project(cwd, query &String) List[ProjectMatch] {
	manifest := find_enclosing_manifest(cwd)
	var root = cwd.clone()
	var all = List[ProjectMatch]()
	var covered = Set[String]()

	if manifest != null {
		root = lexical_path(manifest.clone()).dirname().text

		found := search_input(manifest.clone(), cwd, query, true)
		all.extend(found.matches.clone())
		for path in found.covered {
			covered.add(path.clone())
		}
	}

	var files = List[String]()
	source_files(root, files)

	for file in files {
		if covered.contains(file) { continue }

		found := search_input(file, cwd, query, false)
		all.extend(found.matches.clone())
		for path in found.covered {
			covered.add(path.clone())
		}
	}

	all.sort(compare_match)
	return all.filter(
		m => not (all.any(o => same_place(o, m) and compare_match(o, m) < 0))
	)
}
