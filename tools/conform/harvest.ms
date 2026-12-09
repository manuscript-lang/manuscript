// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// `conform harvest`: turns the repository's Manuscript sources and the ```manuscript fences of the
// documentation into corpus fixtures. Each candidate is classified by asking the ms
// under test to check it: parse errors become `parse` fixtures, type errors `check`
// fixtures, clean programs with
// `main` `run` fixtures and clean programs with `test` blocks `test` fixtures. Expectations are
// recorded afterwards with `ms run tools/conform-run.ms -- --record --prune`.
import (
	Promise, promise from "@std/concurrency/promise.ms",
	JsonValue, parse from "@std/data/json.ms",
	CopyOptions,
	GlobOptions,
	copy,
	create_directory,
	glob,
	remove,
	temporary,
	write_file from "@std/os/fs.ms",
	RunOptions, run from "@std/os/process.ms",
	system_info from "@std/os/system.ms",
	seconds from "@std/time.ms",

	tool_ms from "../lib.ms",
	Args, has, number, one from "./args.ms",
	Meta, parent_length, read_text, render_meta, text_of from "./corpus.ms",
	hostile, slugify, sorted_unique, tags_for from "./tags.ms",
)

SKIP_DIRS List[String] := [
	"vendor", "toolchain", "target", "node_modules", "website", "dist"
]

// What can be fixtured: a single source, or a project directory (has `ms.toml`).
type Candidate {
	// Where it came from, recorded in the fixture header.
	origin String
	// Directory (`snippets`, `e2e`, ...) and slug that make the fixture id.
	category, slug String
	is_project Bool
	text, dir String
}

// What `ms check` said about a candidate.
type Verdict {
	parse_errors, type_errors Bool
	unusable String
}

fn skipped(path String) Bool {
	for part in path.split("/") {
		if part.starts_with(
			"."
		) or SKIP_DIRS.contains(part) { return true }
	}
	return false
}

// The first path segments that name a group of end-to-end fixtures.
E2E_GROUPS := ["accept", "reject", "stdlib", "projects", "shutdown"]

// The category and slug of a harvested path.
fn category_of(relative String) List[String] {
	stem := relative.cut_suffix(".ms") or relative
	rel := stem.cut_prefix("tests/e2e/testdata/") or stem
	parts := rel.split("/")
	first := parts[0].clone()
	category := if E2E_GROUPS.contains(first) {
		f"e2e/{first}"
	} else if first == "bench" or first == "examples" {
		first.clone()
	} else {
		"repo"
	}
	joined := (
		category.starts_with("e2e/")
		or (category != "repo" and parts.length() > 1)
	)
	rest := if joined {
		parts.drop(1).join("-")
	} else {
		rel.replace("/", "-")
	}
	return [category, slugify(rest)]
}

// The directory of `tests/` that a harvested category lands in;
// `tools/conform.ms retag` and a later regrouping move a fixture to its feature.
fn placed(category String) String {
	if category == "e2e/stdlib" { return "lang/stdlib" }
	if category == "e2e/projects" { return "lang/projects" }
	if category == "e2e/reject" { return "diagnostics/harvested" }

	return f"lang/{category.replace("/", "-")}"
}

// Whether `path` is inside the fixture directories of `tests/`.
fn in_corpus(path String) Bool {
	return (
		path.starts_with("tests/lang/")
		or path.starts_with("tests/diagnostics/")
		or path.starts_with("tests/format/")
	)
}

// The directories under `repo` that hold an `ms.toml` outside the corpus.
fn project_dirs(repo String) List[String] {
	var projects = List[String]()

	for entry in glob(repo, GlobOptions(patterns: ["**/ms.toml"])).get_or([]) {
		if skipped(entry.path) or in_corpus(entry.path) { continue }

		dir := entry.path.slice(0, parent_length(entry.path))
		if dir != "" { projects.append(dir.clone()) }
	}

	projects.sort()
	return projects
}

// The loose `.ms` files under `repo`: neither in a project nor in the corpus.
fn loose_files(repo String, projects List[String]) List[String] {
	var files = List[String]()

	for entry in glob(repo, GlobOptions(patterns: ["**/*.ms"])).get_or([]) {
		if (
			skipped(entry.path)
			or entry.path.starts_with("src/stdlib/")
			or in_corpus(entry.path)
		) {
			continue
		}
		if projects.any(project => entry.path.starts_with(f"{project}/")) { continue }

		files.append(entry.path.clone())
	}

	files.sort()
	return files
}

// Candidates found by walking the repository.
fn scan_tree(repo String) List[Candidate] {
	projects := project_dirs(repo.clone())
	var found = List[Candidate]()

	for path in loose_files(repo.clone(), projects.clone()) {
		parts := category_of(path.clone())
		found.append(
			Candidate(
				origin: path.clone(),
				category: parts[0].clone(),
				slug: parts[1].clone(),
				is_project: false,
				text: read_text(f"{repo}/{path}"),
				dir: "",
			)
		)
	}

	for dir in projects {
		parts := category_of(dir.clone())
		found.append(
			Candidate(
				origin: dir.clone(),
				category: parts[0].clone(),
				slug: parts[1].clone(),
				is_project: true,
				text: "",
				dir: f"{repo}/{dir}",
			)
		)
	}

	return found
}

// The ```manuscript fences of one Markdown file as candidates.
fn fences_of(relative, stem, text String) List[Candidate] {
	var found = List[Candidate]()
	var start = 0
	var body = List[String]()
	var inside = false

	for entry in text.split("\n").entries() {
		line := entry.value.clone()
		at := entry.index + 1

		if not inside {
			inside = line.starts_with("```manuscript")

			if inside {
				start = at
				body = List[String]()
			}

			continue
		}

		if not line.starts_with("```") {
			body.append(line.clone())
			continue
		}

		found.append(
			Candidate(
				origin: f"{relative}:{start}",
				category: "docs",
				slug: f"{stem}-{found.length() + 1}",
				is_project: false,
				text: body.join("\n") + "\n",
				dir: "",
			)
		)
		inside = false
	}

	return found
}

// Candidates from ```manuscript fences under `documentation/`.
fn scan_docs(repo String) List[Candidate] {
	var found = List[Candidate]()
	var files = glob(f"{repo}/documentation", GlobOptions(patterns: ["**/*.md"])).get_or(
		[]
	).map(entry => (entry.path.clone()))
	files.sort()

	for file in files {
		relative := f"documentation/{file}"
		text := read_text(f"{repo}/{relative}")
		found.extend(fences_of(relative, slugify(file.replace(".md", "")), text))
	}

	return found
}

fn unusable(reason String) Verdict {
	return Verdict(parse_errors: false, type_errors: false, unusable: reason.clone())
}

// Copies the project at `from` into `to` without hidden or build directories and
// without harness files.
fn copy_project(from, to String) Void {
	void create_directory(to.slice(0, parent_length(to)).clone(), recursive: true).get()
	void copy(from, to, CopyOptions(recursive: true, replace: true)).get()
	for pattern in [
		"**/*.expected.json", "**/conform.meta", "**/.*", "**/node_modules",
		"**/target", "**/vendor", "**/dist"
	] {
		for entry in glob(to, GlobOptions(patterns: [pattern])).get_or([]) {
			void remove(f"{to}/{entry.path}", recursive: true)
		}
	}
}

// Whether a parse or a type error is among the report's diagnostics.
fn verdict_of(report JsonValue) Verdict {
	var verdict = Verdict(parse_errors: false, type_errors: false, unusable: "")
	listed := report.get("diagnostics")
	if listed == null { return verdict }

	for diagnostic in (listed.as_list() or []) {
		phase := diagnostic.get("phase")

		if phase != null and (phase.as_string() or "") == "parse" {
			verdict.parse_errors = true
		} else {
			verdict.type_errors = true
		}
	}

	return verdict
}

fn check_candidate(ms, scratch String, index Int, candidate Candidate) Verdict {
	work := f"{scratch}/c{index}"
	void remove(work, recursive: true)

	var entry = "main.ms"

	if candidate.is_project {
		copy_project(candidate.dir, work)
		entry = "ms.toml"
	} else {
		void create_directory(work.clone(), recursive: true).get()
		if write_file(f"{work}/main.ms", candidate.text, replace: true).wait().is_error() {
			return unusable("cannot write scratch file")
		}
	}

	result := run(
		ms,
		["check", "--only", "types", entry, "--json"],
		RunOptions(cwd: work.clone(), timeout: seconds(120)),
	).wait()
	void remove(work, recursive: true)
	if result.is_error() { return unusable("check timed out or did not start") }

	report := parse(text_of(result.get().stdout)).get_or(JsonValue.Null)
	if report == JsonValue.Null { return unusable("check printed no JSON") }

	return verdict_of(report)
}

fn check_chunk(ms, scratch String, base Int, chunk List[Candidate]) List[Verdict] {
	verdicts := (0..chunk.length()).map(
		offset => check_candidate(ms, scratch, base + offset, chunk[offset])
	)
	return verdicts
}

fn has_test_blocks(text String) Bool {
	return text.contains("\ntest \"") or text.starts_with("test \"")
}

fn has_main(text String) Bool {
	return text.contains("export fn main(")
}

// The text of a project directory's sources, to classify and tag it.
fn project_text(dir String) String {
	var text = ""

	for entry in glob(dir, GlobOptions(patterns: ["**/*.ms", "ms.toml"])).get_or([]) {
		if skipped(entry.path) { continue }

		text += read_text(f"{dir}/{entry.path}") + "\n"
	}

	return text
}

fn header(origin, phase, text String, extra List[String]) Meta {
	var tags = tags_for(text, phase)
	tags.extend(extra)
	return Meta(
		tags: sorted_unique(tags),
		phase: phase.clone(),
		phases: [phase.clone()],
		args: [],
		timeout: 0,
		entry: "",
		origin: origin.clone(),
		deterministic: false,
	)
}

fn strip_headers(source String) String {
	var lines = source.split("\n")
	var skipped_lines = 0
	while (
		skipped_lines < lines.length()
		and lines[skipped_lines].starts_with("// conform:")
	) { skipped_lines += 1 }
	return lines.drop(skipped_lines).join("\n")
}

// Where one fixture is written and what it is made from.
type Place {
	corpus, id, origin String
}

fn write_source(place Place, phase, body String, extra List[String]) Bool {
	path := f"{place.corpus}/{place.id}.ms"
	void create_directory(path.slice(0, parent_length(path)).clone(), recursive: true).get()

	var text = render_meta(header(place.origin, phase, body, extra)) + body
	if not text.ends_with("\n") { text += "\n" }
	return write_file(path, text, replace: true).wait().is_ok()
}

// The phase a fixture runs in: tests, then a program with `main`, else just checked.
fn run_phase(text String) String {
	if has_test_blocks(text) { return "test" }
	if not hostile(text) and has_main(text) { return "run" }

	return "check"
}

fn write_single(
	place Place,
	candidate Candidate,
	verdict Verdict,
	twins Bool,
) List[String] {
	body := strip_headers(candidate.text)
	phase := if verdict.parse_errors {
		"parse"
	} else if verdict.type_errors {
		"check"
	} else {
		run_phase(body)
	}
	var written = List[String]()
	if write_source(place, phase, body, []) { written.append(phase.clone()) }

	// A run/test/check program that is syntactically valid also pins the formatter.
	if twins and not verdict.parse_errors {
		twin := Place(
			corpus: place.corpus.clone(),
			id: f"{place.id}-fmt",
			origin: place.origin.clone(),
		)
		if write_source(twin, "parse", body, ["formatter"]) {
			written.append("parse")
		}
	}

	if phase == "test" and has_main(body) {
		extra := Place(
			corpus: place.corpus.clone(),
			id: f"{place.id}-run",
			origin: place.origin.clone(),
		)
		if write_source(extra, "run", body, []) {
			written.append("run")
		}
	}

	return written
}

fn write_project(place Place, candidate Candidate, verdict Verdict) List[String] {
	text := project_text(candidate.dir)
	phase := if verdict.parse_errors or verdict.type_errors {
		"check"
	} else {
		run_phase(text)
	}
	var phases = [phase.clone()]
	if phase == "test" and not hostile(text) and has_main(text) {
		phases.append("run")
	}

	var written = List[String]()

	for index in 0..phases.length() {
		target := f"{place.corpus}/{place.id}" + if index == 0 { "" } else { "-run" }
		void remove(target, recursive: true)
		copy_project(candidate.dir, target)

		var meta = header(candidate.origin, phases[index], text, ["projects"])
		if phases[index] == "run" { meta.timeout = 120 }
		void write_file(f"{target}/conform.meta", render_meta(meta), replace: true).wait().get()
		written.append(phases[index].clone())
	}

	return written
}

// The candidates without identical sources (a project is always kept), and how many
// duplicates were dropped.
fn unique_candidates(candidates List[Candidate]) List[Candidate] {
	var seen = Set[String]()
	var unique = List[Candidate]()

	for candidate in candidates {
		if not candidate.is_project {
			key := candidate.text.trim().clone()
			if key == "" or seen.contains(key) { continue }

			seen.add(key)
		}

		unique.append(candidate.clone())
	}

	return unique
}

// The verdict of each candidate, checked by `jobs` workers over contiguous chunks.
fn check_all(ms, scratch String, unique List[Candidate], jobs Int) List[Verdict] {
	size := (unique.length() + jobs - 1) / jobs
	var tasks = List[Promise[List[Verdict]]]()
	var start = 0

	while start < unique.length() {
		end := if start + size > unique.length() { unique.length() } else { start + size }
		tool := ms.clone()
		dir := scratch.clone()
		base := start
		mine := unique.drop(start).take(end - start)
		tasks.append(promise(() => ok(check_chunk(tool, dir, base, mine))))
		start = end
	}

	var verdicts = List[Verdict]()
	for task in tasks {
		verdicts.extend(task.wait().get_or([]))
	}
	return verdicts
}

// The first id of the category and slug that is not used yet.
fn free_id(candidate Candidate, used List[String]) String {
	var id = f"{placed(candidate.category)}/{candidate.slug}"
	var n = 1

	while used.contains(id) {
		n += 1
		id = f"{placed(candidate.category)}/{candidate.slug}-{n}"
	}

	return id
}

fn print_summary(
	by_phase Map[String, Int],
	duplicates Int,
	problems List[String],
) Void {
	written := by_phase.values().sum()
	print(
		f"{written} fixtures written, {duplicates} duplicates dropped, {problems.length()} unusable"
	)
	for phase in ["parse", "check", "run", "test"] {
		print(f"  {phase}: {(by_phase.get(phase) or 0)}")
	}
	for problem in problems { print(problem) }
}

fn write_candidate(
	place Place,
	candidate Candidate,
	verdict Verdict,
	twins Bool,
) List[String] {
	if candidate.is_project { return write_project(place, candidate, verdict) }
	return write_single(place, candidate, verdict, twins)
}

export fn harvest(root, corpus String, args Args) Int {
	repo := one(args, "repo", root)
	ms := one(args, "ms", tool_ms(root))
	var candidates = List[Candidate]()
	if not has(args, "no-tree") {
		candidates.extend(scan_tree(repo.clone()))
	}
	if not has(args, "no-docs") {
		candidates.extend(scan_docs(repo.clone()))
	}
	print(f"{candidates.length()} candidates")

	unique := unique_candidates(candidates.clone())
	duplicates := candidates.length() - unique.length()
	scratch := temporary("ms-conform-harvest-").get()
	jobs := number(args, "jobs", system_info().cpu_count).clamp(1, 8)
	verdicts := check_all(ms, scratch.path(), unique.clone(), jobs)
	var used = List[String]()
	var problems = List[String]()
	var by_phase = Map[String, Int]()

	for index in 0..unique.length() {
		candidate := unique[index].clone()
		verdict := verdicts[index].clone()

		if verdict.unusable != "" {
			problems.append(f"UNUSABLE {candidate.origin}: {verdict.unusable}")
			continue
		}

		id := free_id(candidate.clone(), used)
		used.append(id.clone())

		place := Place(corpus: corpus.clone(), id: id, origin: candidate.origin.clone())
		phases := if candidate.is_project {
			write_project(place, candidate, verdict)
		} else {
			write_single(place, candidate, verdict, not has(args, "no-twins"))
		}
		for phase in phases {
			by_phase.add(phase.clone(), (by_phase.get(phase) or 0) + 1)
		}
	}

	print_summary(by_phase, duplicates, problems)
	return 0
}
