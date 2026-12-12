// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Repository invariants that no compiler or test run enforces (`make repo-check`):
//   - every tracked .ms source is formatted (`ms fmt --check`),
//   - nested matches stay out of .ms sources and Markdown code fences (`ms check --only lint --syntax`, MSL107),
//   - every .ms source passes `ms check --only lint --deny-warnings`, except the benchmarks and the
//     deliberate probes and demos named in `unlinted`,
//   - .msversion is a calendar version and the VS Code extension carries it,
//   - ci.yml runs on every pull request without path filters,
//   - no file keeps a merge conflict marker (`<<<<<<< ` or `>>>>>>> ` at the start of a line),
//   - design/wiki/ domain indexes, index.yml paths, and wiki/skill relative links stay valid.
// `licenses` writes documentation/contributing/dependency-licenses.json from
// src/third_party/c-libs.lock and the bundled notice files; `licenses --check` fails
// when the checked-in file differs. MS names the ms to run. Usage:
//   ms run tools/repo-check.ms [-- licenses [--check]]
import (
	Promise, promise from "@std/concurrency/promise.ms",
	read_file, write_file from "@std/os/fs.ms",
	args, working_directory from "@std/os/process.ms",
	system_info from "@std/os/system.ms",

	capture, env, file_sha256, note, run_program, tool_ms from "./lib.ms",
	stdlib_issues from "./stdlib-rules.ms",
)

// Paths whose sources are not ours to rewrite, or are negative fixtures on purpose.
fn skipped(path &String) Bool {
	return (
		path.starts_with("vendor/") or path.starts_with("website/themes/")
		or path.starts_with("tests/lang/") or path.starts_with("tests/diagnostics/")
		or path.starts_with("tests/format/") or path.starts_with("tests/commands/")
		or path.starts_with("bench/agent/results/sources/")
		or path.contains("/third_party/") or path.contains("/tests/")
	)
}

// Sources that stay out of the lint gate on purpose: benchmark ports mirror other
// languages, the check probes pin exact allocation counts and loop shapes, the demos
// exist to show diagnostics, three test inputs are incomplete or wrong on purpose, and
// one example needs a package download to check at all. `tools/ms1/` waits for its port
// to
// `UInt` lengths and indexes (Chinmay approved the exemption, 2026-12-09); remove it then.
fn unlinted(path &String) Bool {
	return (
		path.starts_with("bench/") or path.starts_with("tests/checks/")
		or path.starts_with("examples/tooling-demo/")
		or path.starts_with("examples/postgres-service/")
		or path.starts_with("website/screenshots/screencast/")
		or path.starts_with("tools/ms1/") or path == "tests/docs/syntax.ms"
		or path == "tests/lsp/workspace/needs.ms"
		or path == "tools/count-check-selftest/rejected.ms"
	)
}

// Tracked and untracked-but-not-ignored files, `/`-separated.
fn repository_files() List[String] {
	var files = List[String]()
	listing := capture(
		env("GIT", "git"),
		["ls-files", "--cached", "--others", "--exclude-standard", "--deduplicate"]
	)

	for line in listing.split("\n") {
		path := line.trim()
		if path != "" { files.append(path.clone()) }
	}

	return files
}

fn text_of(path &String) String {
	if bytes := read_file(path).wait() {
		return (bytes.decode_utf8() or "").replace("\r\n", "\n")
	}
	return ""
}

// ---- formatting and nested matches ----

// The command lines that run `ms <head...> <paths...>` over `paths` in batches, so each
// command line stays short.
fn batches(head, paths &List[String]) List[List[String]] {
	var found = List[List[String]]()
	var at UInt = 0

	while at < paths.length() {
		var arguments = head.clone()
		var end = at + 200
		if end > paths.length() { end = paths.length() }
		arguments.extend(paths.slice(at, end).get())
		found.append(arguments)
		at = end
	}

	return found
}

// Runs each of `commands` with `ms` one after another and counts the ones that fail.
fn run_chunk(ms &String, commands &List[List[String]]) Int {
	var failing = 0
	for arguments in commands {
		if run_program(ms.clone(), arguments.clone()) != 0 { failing += 1 }
	}
	return failing
}

// Runs every command with `ms`, as many at once as there are logical processors (at
// most 8), and counts the ones that fail. The commands are independent checks of
// different files, so the wall time falls with the processors instead of adding up.
fn run_parallel(ms &String, commands &List[List[String]]) Int {
	var jobs = system_info().cpu_count
	if jobs > 8 { jobs = 8 }
	if jobs < 1 { jobs = 1 }

	count := jobs

	// A promise reads its captures until it is dropped, so the chunks outlive the loop
	// that starts them.
	chunks := (0..count).map(
		worker => (0..commands.length()).filter(
			index => index % count == worker
		).map(index => commands[index].clone())
	)
	var tasks = List[Promise[Int]]()

	for worker in 0..count {
		tool := ms.clone()
		mine := chunks[worker].clone()
		tasks.append(promise(() => ok(run_chunk(tool, mine))))
	}

	return tasks.map(task => task.wait().get_or(1)).sum()
}

// The directories (with a trailing slash) of the projects, each holding an `ms.toml`,
// that are ours.
fn project_dirs(files &List[String]) List[String] {
	return files.filter(
		path => path.ends_with("/ms.toml") and not skipped(path.clone())
	).map(path => (path.cut_suffix("ms.toml") or path).clone())
}

// The directory of the innermost project that holds `path`, or "" when none does.
fn innermost_project(path &String, dirs &List[String]) String {
	var best = ""
	for dir in dirs {
		if path.starts_with(dir) and dir.length() > best.length() {
			best = dir.clone()
		}
	}
	return best
}

// The files with one of `extensions` that are ours.
fn sources(files, extensions &List[String]) List[String] {
	var found = List[String]()

	for path in files {
		if skipped(path) { continue }

		for extension in extensions {
			if path.ends_with(extension) { found.append(path.clone()) }
		}
	}

	return found
}

// ---- merge conflict markers ----

// The lines of our text files that a failed merge left behind.
// The only files that belong at the repository root. A stray file there is
// usually a test or script that wrote into its working directory.
root_files := [
	".gitattributes", ".gitignore", ".msversion", ".node-version", "AGENTS.md",
	"CHANGELOG.md", "CLAUDE.md", "CMakeLists.txt", "CMakePresets.json", "LICENSE",
	"Makefile", "README.md", "VISION.md"
]

fn root_file_issues(files &List[String]) List[String] {
	var issues = List[String]()

	for path in files {
		if path.contains("/") or root_files.contains(path.clone()) { continue }

		issues.append(
			f"{path}: unexpected file at the repository root; delete it, or find the test or script that wrote it"
		)
	}

	return issues
}

fn conflict_marker_issues(files &List[String]) List[String] {
	var issues = List[String]()
	extensions := [
		".ms", ".md", ".c", ".h", ".yml", ".yaml", ".toml", ".json", ".txt", ".cmake",
		".sh"
	]

	for path in files {
		if path.contains("/third_party/") or path.starts_with("vendor/") { continue }
		if not extensions.any(e => path.ends_with(e)) { continue }

		var number = 0

		for line in text_of(path.clone()).split("\n") {
			number += 1
			if line.starts_with("<<<<<<< ") or line.starts_with(">>>>>>> ") {
				issues.append(
					f"{path}:{number}: merge conflict marker; resolve the merge"
				)
			}
		}
	}

	return issues
}

// ---- release pins ----

// `YYYY.M.PATCH`: a year, a month 1 to 12 and a patch, no leading zeros, so it is valid semver.
fn plain_number(part &String) Bool {
	if part == "0" { return true }
	if part == "" or part.starts_with("0") { return false }

	for c in part.chars() {
		if c < "0" or c > "9" { return false }
	}
	return true
}

fn calendar_error(version &String) String {
	parts := version.split(".")
	if parts.length() != 3 { return "write YYYY.M.PATCH, for example 2026.11.0" }
	if not (
		plain_number(parts[0].clone()) and plain_number(parts[1].clone())
		and plain_number(parts[2].clone())
	) {
		return "each part is digits with no leading zero, so the version is valid semver"
	}
	if parts[0].length() != 4 { return "the year has four digits" }

	month := parts[1].parse_int() or 0
	if month < 1 or month > 12 { return "the month is 1 to 12" }

	return ""
}

// The first `"version": "..."` value in a package.json text.
fn manifest_version(manifest &String) String {
	marker := "\"version\": \""
	at := manifest.index_of(marker)
	if at == null { return "" }

	rest := manifest.slice(at + marker.length(), manifest.length())
	close := rest.index_of("\"")
	if close == null { return "" }

	return rest.slice(0, close).clone()
}

fn release_pins() List[String] {
	var issues = List[String]()
	version := text_of(".msversion").trim()

	if version == "" {
		issues.append("cannot read .msversion")
		return issues
	}

	why := calendar_error(version.clone())
	if why != "" {
		issues.append(f".msversion \"{version}\": {why}")
	}

	declared := manifest_version(text_of("extensions/vscode/package.json"))
	if declared != version {
		issues.append(
			f"extensions/vscode/package.json version {declared} disagrees with .msversion"
		)
	}
	return issues
}

// ---- workflow triggers ----

fn indent_of(line &String) UInt {
	return line.length() - line.trim_start().length()
}

// The child lines of `key:` at `indent`, up to the next sibling; empty when the key is
// absent.
fn block(lines &List[String], key &String, indent UInt) List[String]? {
	head := f"{" ".repeat(indent)}{key}:"
	var found UInt? = null
	var at UInt = 0

	for line in lines {
		if line.trim_end() == head or line.starts_with(f"{head} ") {
			found = at
			break
		}

		at += 1
	}

	start := found
	if start == null { return null }

	var kept = List[String]()

	for line in lines.slice(start + 1, lines.length()).get() {
		if line.trim() != "" and indent_of(line.clone()) <= indent { break }

		kept.append(line.clone())
	}

	return kept
}

// A problem with the workflow's triggers, or empty: it must run on every pull request
// whatever files change.
fn trigger_error(text &String) String {
	lines := text.split("\n")
	on := block(lines, "on", 0) or []
	unfiltered := "required checks must run on every pull request without path filters"
	pull := block(on.clone(), "pull_request", 2)
	if pull == null { return unfiltered }

	for line in pull {
		if line.trim_start().starts_with("paths") { return unfiltered }
	}
	return ""
}

fn workflow_triggers() List[String] {
	path := ".github/workflows/ci.yml"
	why := trigger_error(text_of(path))
	if why == "" { return [] }

	return [f"{path}: {why}"]
}

// ---- wiki integrity ----

fn parent_dir(path &String) String {
	at := path.last_index_of("/")
	if at == null { return "" }

	return path.slice(0, at).clone()
}

// The non-empty path segments of `text`, `.` dropped.
fn segments(text &String) List[String] {
	return text.split("/").filter(p => p != "" and p != ".").map(p => p.clone())
}

fn resolve_rel(base, rel &String) String {
	var parts = segments(base)

	for p in segments(rel) {
		if p != ".." {
			parts.append(p.clone())
		} else if parts.is_empty() {
			return ""
		} else {
			void parts.pop()
		}
	}

	return parts.join("/")
}

fn path_exists(resolved &String, file_set &Set[String], files &List[String]) Bool {
	if resolved == "" { return false }
	if file_set.contains(resolved.clone()) { return true }

	prefix := f"{resolved}/"
	for f in files {
		if f.starts_with(prefix.clone()) { return true }
	}
	return false
}

fn strip_inline_code(line &String) String {
	chars := line.chars()
	var out = ""
	var open_ticks = 0
	var i UInt = 0
	n := chars.length()

	while i < n {
		if chars[i] == "`" {
			var ticks = 0

			while i < n and chars[i] == "`" {
				ticks += 1
				i += 1
			}

			if open_ticks == 0 {
				open_ticks = ticks
			} else if ticks == open_ticks {
				open_ticks = 0
			}

			continue
		}

		if open_ticks == 0 { out += chars[i] }
		i += 1
	}

	return out
}

// The link targets of one line of Markdown outside inline code, a title after a space
// dropped.
fn line_targets(clean &String) List[String] {
	var targets = List[String]()
	var at UInt = 0

	while at < clean.length() {
		rest := clean.slice(at, clean.length())
		open := rest.index_of("](")
		if open == null { break }

		after_open := rest.slice(open + 2, rest.length())
		close := after_open.index_of(")")
		if close == null { break }

		target := before_marker(after_open.slice(0, close).trim(), " ")
		if target != "" { targets.append(target) }
		at += open + 2 + close + 1
	}

	return targets
}

fn link_targets(text &String) List[String] {
	var targets = List[String]()
	var in_fence = false

	for raw_line in text.split("\n") {
		trimmed := raw_line.trim_start()

		if trimmed.starts_with("```") or trimmed.starts_with("~~~") {
			in_fence = not in_fence
		} else if not in_fence {
			targets.extend(line_targets(strip_inline_code(raw_line.clone())))
		}
	}

	return targets
}

fn before_marker(text, marker &String) String {
	at := text.index_of(marker)
	if at == null { return text.clone() }

	return text.slice(0, at).clone()
}

fn check_doc_links(
	path &String, file_set &Set[String], files &List[String]
) List[String] {
	var issues = List[String]()
	base := parent_dir(path.clone())

	for target in link_targets(text_of(path.clone())) {
		if (
			target.starts_with("http://") or target.starts_with("https://")
			or target.starts_with("mailto:") or target.starts_with("#")
		) {
			continue
		}

		rel := before_marker(target.clone(), "#")
		if rel == "" { continue }

		resolved := resolve_rel(base.clone(), rel)
		if not path_exists(resolved, file_set.clone(), files.clone()) {
			issues.append(f"{path}: broken link `{target}`")
		}
	}

	return issues
}

// The pages of each wiki domain (the files directly below `design/wiki/<domain>/`), and
// the domains themselves; a domain with only an index has an empty set.
fn wiki_domains(files &List[String]) Map[String, Set[String]] {
	var pages = Map[String, Set[String]]()

	for f in files {
		if not f.starts_with("design/wiki/") or not f.ends_with(".md") { continue }

		sub := f.slice(12, f.length())
		slash := sub.index_of("/")
		if slash == null { continue }

		dom := sub.slice(0, slash).clone()
		name := sub.slice(slash + 1, sub.length()).clone()
		if name.contains("/") { continue }

		var found = (pages.get(dom.clone()) or Set[String]()).clone()
		if name != "index.md" { found.add(name) }
		pages[dom] = found
	}

	return pages
}

// The pages a domain index links: bare file names, other than itself.
fn linked_pages(index_text &String) Set[String] {
	var linked = Set[String]()

	for target in link_targets(index_text) {
		if (
			target.starts_with("http://") or target.starts_with("https://")
			or target.contains("/")
		) {
			continue
		}

		page := before_marker(target.clone(), "#")
		if page.ends_with(".md") and page != "index.md" { linked.add(page) }
	}

	return linked
}

fn wiki_index_issues(files &List[String]) List[String] {
	var issues = List[String]()
	domains := wiki_domains(files)

	for dom in domains.keys() {
		index_path := f"design/wiki/{dom}/index.md"
		index_text := text_of(index_path.clone())

		if index_text == "" {
			issues.append(f"{index_path}: missing domain index")
			continue
		}

		linked := linked_pages(index_text)
		actual := domains.get(dom.clone()) or Set[String]()
		for page in actual.filter(page => not linked.contains(page.clone())) {
			issues.append(f"{index_path}: missing link to `{page}`")
		}
		for page in linked.filter(page => not actual.contains(page.clone())) {
			issues.append(f"{index_path}: links nonexistent `{page}`")
		}
	}

	return issues
}

// The directory or file a glob of `design/wiki/index.yml` starts at.
fn glob_prefix(glob &String) String {
	if glob.ends_with("/**") {
		return glob.slice(0, glob.length() - 3).clone()
	}
	if glob.ends_with("/*") {
		return glob.slice(0, glob.length() - 2).clone()
	}

	return glob.clone()
}

fn wiki_yml_issues(files &List[String]) List[String] {
	var issues = List[String]()

	for raw in text_of("design/wiki/index.yml").split("\n") {
		trimmed := raw.trim()
		if not trimmed.starts_with("- \"") or not trimmed.ends_with("\"") { continue }

		glob := trimmed.slice(3, trimmed.length() - 1).clone()
		prefix := glob_prefix(glob.clone())
		dir_prefix := f"{prefix}/"
		if not files.any(f => f == prefix or f.starts_with(dir_prefix.clone())) {
			issues.append(f"design/wiki/index.yml: path `{glob}` matches nothing")
		}
	}

	return issues
}

fn wiki_issues(files &List[String]) List[String] {
	var issues = wiki_index_issues(files.clone())
	issues = issues.concat(wiki_yml_issues(files.clone()))

	var file_set = Set[String]()
	for f in files { file_set.add(f.clone()) }

	for f in files {
		if not f.ends_with(".md") { continue }

		if f == "AGENTS.md" or f.starts_with(
			"design/wiki/"
		) or f.starts_with("skills/") {
			issues = issues.concat(
				check_doc_links(
					f.clone(), file_set.clone(), files.clone()
				)
			)
		}
	}

	return issues
}

// ---- licenses ----

inventory := "documentation/contributing/dependency-licenses.json"
notice_roots := ["website/themes/hugo-book", "skills"]
notice_names := ["LICENSE", "COPYING", "PATENTS"]

fn quoted(text &String) String {
	return f"\"{text.replace("\\", "\\\\").replace("\"", "\\\"")}\""
}

// `key=value` field of a c-libs.lock line, or empty.
fn field(line, key &String) String {
	for part in line.split(" ") {
		if part.starts_with(f"{key}=") {
			return part.slice(key.length() + 1, part.length()).clone()
		}
	}
	return ""
}

// The license file a lock line vendors: the entry of `paths=` that names one.
fn license_path(name, line &String) String {
	for entry in field(line.clone(), "paths").split(",") {
		base := entry.split("/").last().clone() or ""
		for stem in ["LICENSE", "LICENCE", "COPYING"] {
			if base.starts_with(stem) { return f"src/third_party/{name}/{entry}" }
		}
	}

	return ""
}

fn notices_under(files &List[String]) List[String] {
	var found = List[String]()

	for path in files {
		for root in notice_roots {
			if not path.starts_with(f"{root}/") { continue }

			base := path.split("/").last().clone() or ""
			if notice_names.contains(base) {
				found.append(path.clone())
			}
		}
	}

	return found
}

fn libraries(lock &String) List[String] {
	var entries = List[String]()

	for line in lock.split("\n") {
		if line == "" or line.starts_with("#") { continue }

		name := line.split(" ")[0].clone()
		path := license_path(name.clone(), line.clone())
		digest := if path != "" { file_sha256(path.clone()) } else { "" }
		version := quoted(field(line.clone(), "version"))
		entries.append(
			f"    \{\"name\": {quoted(name)}, \"version\": {version}, \"license\": {quoted(path)}, \"sha256\": {quoted(digest)}\}"
		)
	}

	return entries
}

fn inventory_text(files &List[String]) String {
	var notices = List[String]()

	for path in notices_under(files) {
		digest := quoted(file_sha256(path.clone()))
		notices.append(
			f"    \{\"path\": {quoted(path.clone())}, \"sha256\": {digest}\}"
		)
	}

	notices.sort()

	separator := ",\n"
	known := libraries(text_of("src/third_party/c-libs.lock")).join(separator.clone())
	listed := notices.join(separator)
	return f"\{\n  \"libraries\": [\n{known}\n  ],\n  \"notices\": [\n{listed}\n  ]\n\}\n"
}

fn licenses(check Bool) Int {
	files := repository_files()

	if files.is_empty() {
		note(
			"git listed no files; run from the repository root with git on PATH, or name it in GIT"
		)
		return 1
	}

	wanted := inventory_text(files)

	if check {
		if text_of(inventory) == wanted { return 0 }

		note("dependency licenses changed; run make licenses")
		return 1
	}

	void write_file(inventory, wanted, replace: true).wait().get()
	return 0
}

// ---- main ----

fn main() Int {
	words := args()
	if not words.is_empty() and words[0] == "licenses" {
		return licenses(words.contains("--check"))
	}

	root := working_directory().get()
	ms := tool_ms(root)
	files := repository_files()

	if files.is_empty() {
		note(
			"git listed no files; run from the repository root with git on PATH, or name it in GIT"
		)
		return 1
	}

	// Formatting, lint and the syntax-only lint look at the same files independently,
	// so all their batches run together. A project lints all its modules in one
	// session, which is far cheaper than naming its files, where every file lints the
	// modules it imports again; only the projects that hold a deliberate probe
	// (`unlinted`) are linted file by file.
	all_ms := sources(files.clone(), [".ms"])
	dirs := project_dirs(files.clone())
	probed := all_ms.filter(path => unlinted(path.clone())).map(
		path => innermost_project(path.clone(), dirs.clone())
	)
	whole := dirs.filter(dir => not probed.contains(dir.clone()))
	loose := all_ms.filter(path => not unlinted(path.clone())).filter(
		path => not whole.contains(
			innermost_project(path.clone(), dirs.clone())
		)
	)
	lint := ["check", "--only", "lint", "--deny-warnings"]
	var commands = batches(["fmt", "--check"], all_ms.clone())
	commands = commands.concat(batches(lint.clone(), loose))
	commands = commands.concat(whole.map(dir => lint.concat([f"{dir}ms.toml"])))

	// The standard library is linted as the bundled `@std/` modules too, so the
	// findings a program sees through `ms check --only lint --std` stay at zero.
	// `--std` loads every bundled module for each input it is given, so one input
	// lints them all; naming the whole directory repeats that once per file (97 s).
	// `tools/stdlib-lint/ms.toml` carries this repository's own lint settings for them.
	commands = commands.concat([lint.concat(["--std", "tools/stdlib-lint/ms.toml"])])
	commands = commands.concat(
		batches(
			["check", "--only", "lint", "--syntax"], sources(files, [".ms", ".md"])
		)
	)

	failing := run_parallel(ms.clone(), commands)
	var issues = release_pins()
	issues = issues.concat(stdlib_issues(files.clone()))
	issues = issues.concat(workflow_triggers())
	issues = issues.concat(wiki_issues(files.clone()))
	issues = issues.concat(conflict_marker_issues(files.clone()))
	issues = issues.concat(root_file_issues(files.clone()))
	for issue in issues {
		note(issue.clone())
	}
	if failing != 0 or not issues.is_empty() { return 1 }

	print(
		"Formatting, lint, nested matches, release pins, workflow triggers, conflict markers and wiki agree."
	)
	return 0
}
