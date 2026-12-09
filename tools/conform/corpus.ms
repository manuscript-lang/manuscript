// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// The conformance corpus on disk: fixture discovery and the `// conform:` metadata,
// shared by the runner (tools/conform-run.ms) and the corpus commands
// (tools/conform.ms).
import (
	Bytes from "@std/bytes.ms",
	JsonValue, parse, stringify from "@std/data/json.ms",
	CopyOptions,
	GlobOptions,
	access,
	copy,
	glob,
	read_file,
	remove from "@std/os/fs.ms",

	inline_lines from "./expect.ms",
)

// The directories of `tests/` that hold fixtures; the rest of `tests/` (lsp, docs,
// checks, commands) are other kinds of test.
FIXTURE_DIRS List[String] := ["lang", "diagnostics", "format"]

// Glob patterns for files named `name` anywhere below the fixture directories.
export fn within(name String) List[String] {
	return FIXTURE_DIRS.map(dir => f"{dir}/**/{name}")
}

// Glob patterns for the sources and project markers below the fixture directories.
fn fixture_files() List[String] {
	var patterns = within("*.ms")
	patterns.extend(within("conform.meta"))
	return patterns
}

// A recorded fixture: a single .ms file (with an optional support/ directory beside it)
// or a project directory.
export type Fixture {
	id, phase, path String
	is_dir Bool
	entry String
	args List[String]
	stdin Bytes
	timeout Int
	tags List[String]
	deterministic Bool
	sidecar String
	expected JsonValue
	// The trailing `// expect-` lines of the file; a fixture with any has no
	// sidecar.
	inline List[String]
	// A phase after the first in the file's `phase=a,b` header: the program is checked
	// by that phase's default expectation (a clean parse, already formatted for
	// `parse`), with nothing recorded.
	secondary Bool
}

// The `// conform:` header of a fixture.
export type Meta {
	tags List[String]
	phase String
	phases List[String]
	args List[String]
	timeout Int
	entry, origin String
	deterministic Bool
}

export fn text_of(data Bytes) String {
	return (data.decode_utf8() or "").clone()
}

export fn string_member(value JsonValue, key String) String {
	found := value.get(key)
	if found != null { return found.as_string().clone() or "" }

	return ""
}

export fn parent_length(path String) Int {
	var at = path.length()

	while at > 0 {
		at -= 1

		last := path.slice(at, at + 1)
		if last == "/" or last == "\\" { return at }
	}

	return 0
}

// The `key=value` pairs of the `// conform:` header lines of `text`: up to the first
// line that is neither a comment nor blank.
fn header_pairs(text String) List[List[String]] {
	var pairs = List[List[String]]()

	for line in text.split("\n") {
		trimmed := line.trim()
		if trimmed == "" or trimmed.starts_with(
			"#"
		) { continue }

		if not trimmed.starts_with("// conform:") {
			if trimmed.starts_with("//") { continue }

			break
		}

		rest := trimmed.slice("// conform:".length(), trimmed.length()).trim()
		at := rest.index_of("=") or (-1)
		if at < 0 { continue }

		pairs.append(
			[
				rest.slice(0, at).trim().clone(),
				rest.slice(at + 1, rest.length()).trim().clone(),
			]
		)
	}

	return pairs
}

// The strings of a JSON list, or none when `value` is not one.
fn json_strings(value String) List[String] {
	document := parse(value).get_or(JsonValue.Null).as_list() or []
	return document.map(item => (item.as_string() or "").clone())
}

// Reads one header line into `meta`; a key it does not know is ignored.
fn apply_header(var meta Meta, key, value String) Void {
	if key == "tags" {
		meta.tags.extend(
			value.split(",").map(
				tag => tag.trim().clone()
			).filter(tag => (tag != ""))
		)
	} else if key == "phase" {
		meta.phases = value.split(",").map(name => name.trim().clone())
		meta.phase = meta.phases[0].clone()
	} else if key == "timeout" {
		meta.timeout = value.parse_int() or 0
	} else if key == "entry" {
		meta.entry = value.clone()
	} else if key == "origin" {
		meta.origin = value.clone()
	} else if key == "deterministic" {
		meta.deterministic = value == "true"
	} else if key == "args" {
		meta.args.extend(json_strings(value))
	}
}

// The header lines of `text`: `// conform: key=value`, up to the first line that is not
// a comment or blank.
export fn parse_meta(text String) Meta {
	var meta = Meta(
		tags: [],
		phase: "",
		phases: [],
		args: [],
		timeout: 0,
		entry: "",
		origin: "",
		deterministic: false,
	)
	for pair in header_pairs(text) {
		apply_header(meta, pair[0].clone(), pair[1].clone())
	}
	return meta
}

export fn selected(id String, filters List[String]) Bool {
	if filters.is_empty() { return true }

	for filter in filters {
		if id.contains(filter) { return true }
	}
	return false
}

export fn read_text(path String) String {
	return text_of(read_file(path).wait().get_or("".to_bytes()))
}

// The directories below `root` that hold a `conform.meta`, each ending in `/`.
export fn project_roots(root String) List[String] {
	return glob(root, GlobOptions(patterns: within("conform.meta"))).get_or([]).map(
		entry => entry.path.slice(
			0,
			entry.path.length() - "conform.meta".length(),
		).clone()
	)
}

// The files below `root` that may hold a fixture, sorted; `support` directories hold
// shared files.
fn candidate_files(root String) List[String] {
	var candidates = glob(root, GlobOptions(patterns: fixture_files())).get_or(
		[]
	).filter(
		entry => not (
			entry.path.contains("/support/")
			or entry.path.starts_with("support/")
		)
	).map(entry => entry.path.clone())
	candidates.sort()
	return candidates
}

// The fixture of `phase` that `candidate` holds, when `filters` select it and its
// header lists the phase.
// The id of the fixture that `candidate` (a `conform.meta` or a `.ms` file) names.
fn fixture_id(candidate String, is_dir Bool) String {
	suffix := if is_dir { "/conform.meta" } else { ".ms" }
	return candidate.slice(0, candidate.length() - suffix.length()).clone()
}

// A file that belongs to a fixture: `name` inside a project directory, else the id with
// `suffix` beside the fixture.
fn companion(root, id String, is_dir Bool, name, suffix String) String {
	if is_dir { return f"{root}/{id}/{name}" }
	return f"{root}/{id}{suffix}"
}

fn fixture_of(root, phase, candidate String, projects, filters List[String]) Fixture? {
	is_dir := candidate.ends_with("conform.meta")
	id := fixture_id(candidate, is_dir)
	if not is_dir and under_project(id, projects) { return null }
	if not selected(id, filters) { return null }

	path := if is_dir { f"{root}/{id}" } else { f"{root}/{id}.ms" }
	source := read_text(if is_dir { f"{path}/conform.meta" } else { path.clone() })
	meta := parse_meta(source)
	if not meta.phases.contains(phase) { return null }

	sidecar := companion(root, id, is_dir, "expected.json", ".expected.json")
	recorded := parse(read_text(sidecar)).get_or(JsonValue.Null).get("expected")
	stdin_path := companion(root, id, is_dir, "conform.stdin", ".stdin")
	entry := if meta.entry != "" {
		meta.entry.clone()
	} else {
		default_entry(id, path, is_dir)
	}
	return Fixture(
		id: id.clone(),
		phase: phase.clone(),
		path: path.clone(),
		is_dir: is_dir,
		entry: entry,
		args: meta.args.clone(),
		stdin: if access(stdin_path, 0).is_ok() {
			read_file(stdin_path).wait().get()
		} else {
			"".to_bytes()
		},
		timeout: meta.timeout,
		tags: meta.tags.clone(),
		deterministic: meta.deterministic,
		sidecar: sidecar.clone(),
		expected: (recorded or JsonValue.Null).clone(),
		inline: inline_lines(source),
		secondary: meta.phase != phase,
	)
}

// The entry of a fixture that names none: `ms.toml` of a project, or the file's own
// name.
fn default_entry(id, path String, is_dir Bool) String {
	if not is_dir {
		return id.slice(parent_length(id) + 1, id.length()) + ".ms"
	}
	if access(f"{path}/ms.toml", 0).is_ok() { return "ms.toml" }

	return ""
}

// The recorded fixtures of `phase` under `root`, in id order. A directory named
// `support` holds shared files, not fixtures, and nothing below a project directory is
// a fixture.
export fn fixtures(root, phase String, filters List[String]) List[Fixture] {
	var found = List[Fixture]()
	projects := project_roots(root)

	for candidate in candidate_files(root) {
		loaded := fixture_of(root, phase, candidate, projects, filters)
		if loaded != null { found.append(loaded) }
	}

	return found
}

// True when `id` names something below a project directory (ids and `projects` entries
// are `/`-separated, each project ending in `/`).
export fn under_project(id String, projects List[String]) Bool {
	for project in projects {
		if project != "" and id.starts_with(project) { return true }
	}
	return false
}

// Copies the fixture's inputs into `work`: a project directory without its harness
// files, or a single file with the support/ directory beside it.
export fn materialize(fx Fixture, work String) Void {
	if fx.is_dir {
		void copy(
			fx.path.clone(),
			work.clone(),
			CopyOptions(recursive: true, replace: true),
		).get()
		for name in ["conform.meta", "expected.json", "conform.stdin"] {
			void remove(f"{work}/{name}")
		}
		return
	}

	void copy(fx.path.clone(), f"{work}/{fx.entry}").get()

	support := f"{fx.path.slice(0, parent_length(fx.path))}/support"
	if access(support, 0).is_ok() {
		void copy(
			support,
			f"{work}/support",
			CopyOptions(recursive: true, replace: true),
		).get()
	}
}

// The `// conform:` header lines of `meta`, as `parse_meta` reads them.
export fn render_meta(meta Meta) String {
	var out = f"// conform: tags={meta.tags.join(",")}\n"
	if not meta.phases.is_empty() {
		out += f"// conform: phase={meta.phases.join(",")}\n"
	}
	if meta.origin != "" { out += f"// conform: origin={meta.origin}\n" }

	if not meta.args.is_empty() {
		items := meta.args.map(arg => JsonValue.StringValue(arg.clone()))
		out += f"// conform: args={stringify(JsonValue.ArrayValue(items)).get()}\n"
	}

	if meta.timeout > 0 { out += f"// conform: timeout={meta.timeout}\n" }
	if meta.entry != "" { out += f"// conform: entry={meta.entry}\n" }
	if meta.deterministic { out += "// conform: deterministic=true\n" }
	return out
}

// The ids of every fixture under `root`, whatever its phase header says: a `.ms` file
// outside
// `support/` directories and outside project directories, or a project directory.
export fn candidate_ids(root String) List[String] {
	projects := glob(root, GlobOptions(patterns: within("conform.meta"))).get_or(
		[]
	).map(
		entry => entry.path.slice(
			0,
			entry.path.length() - "conform.meta".length(),
		).clone()
	)
	var ids = List[String]()

	for entry in glob(root, GlobOptions(patterns: fixture_files())).get_or([]) {
		if entry.path.contains(
			"/support/"
		) or entry.path.starts_with(
			"support/"
		) { continue }

		if entry.path.ends_with("conform.meta") {
			ids.append(
				entry.path.slice(
					0,
					entry.path.length() - "/conform.meta".length(),
				).clone()
			)
			continue
		}

		id := entry.path.slice(0, entry.path.length() - ".ms".length())
		if not under_project(id, projects) { ids.append(id.clone()) }
	}

	ids.sort()
	return ids
}
