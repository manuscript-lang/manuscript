// ms: allow_effect std.clock.read
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read
// ms: allow_effect std.console.write
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// The conformance corpus commands that are not a replay: `list`, `stats`, `lint`,
// `retag`, `diff`,
// `fuzz-gen`, `fuzz` and `harvest`. The replay and recording of expectations is tools/conform-run.ms.
// Usage: ms run tools/conform.ms -- <command> [options]; `--help` lists them. MS names
// the ms under test (default .artifacts/build/ci/src/cli/ms); `--corpus DIR` names the
// fixtures directory (default tests; only lang, diagnostics and format hold fixtures).
import (
	JsonValue, parse from "@std/data/json.ms",
	GlobOptions, glob, write_file from "@std/os/fs.ms",
	args, working_directory from "@std/os/process.ms",

	Args, has, one, parse_args from "./conform/args.ms",
	Fixture, candidate_ids, parse_meta, project_roots, read_text, render_meta,
	within from "./conform/corpus.ms",
	run_diff from "./conform/diff.ms",
	fuzz, fuzz_gen from "./conform/fuzz_commands.ms",
	harvest from "./conform/harvest.ms",
	Filter, filter_of, select from "./conform/select.ms",
	run_suite from "./conform/suite.ms",
	imports_of, tag_allowed, tier_of from "./conform/tags.ms",
)

USAGE String := """
conform: corpus commands (the replay is tools/conform-run.ms)

usage: ms run tools/conform.ms -- <command> [options]

commands:
  list      list fixtures (id, phase, tags)
  stats     count fixtures per phase and tag
  lint      validate fixture metadata and expectation files
  retag     recompute tier-* tags on every fixture from its imports
  diff      run two ms binaries on the corpus and compare them directly:
            --ms-a PATH --ms-b PATH [--build-type-a T] [--build-type-b T]
  fuzz-gen  write deterministic generated fixtures into the corpus:
            --kind run|type|syntax --seeds A..B
  fuzz      differential fuzzing: generate programs, run --oracle and --ms, compare:
            --oracle PATH --kind K --seeds A..B [--save DIR]
  harvest   turn repository sources and documentation fences into fixtures:
            [--no-docs] [--no-tree] [--no-twins] (then record with `ms run tools/conform-run.ms -- --record --prune`)
  suite     replay the corpus, command fixtures, lint and runner self-tests:
            [--only commands] [--enforce]

selection (list, stats, diff):
  --tag T[,T]   only fixtures with any of these tags (repeatable)
  --exclude-tag T   skip fixtures with this tag
  --phase P[,P]   parse, check, run or test
  --id TEXT   only fixtures whose id contains TEXT
  --shard I/N   every Nth fixture starting at I (0-based)
  --jobs N   parallel fixtures (default: every processor, at most 8)
"""

fn corpus_of(root &String, args &Args) String {
	return one(args, "corpus", f"{root}/tests")
}

fn list_command(corpus &String, filter &Filter) Int {
	for fx in select(corpus, filter) {
		print(f"{fx.id}\t{fx.phase}\t{fx.tags.join(",")}")
	}
	return 0
}

fn count_of(counts &Map[String, Int], key &String) Int {
	return counts.get(key) or 0
}

fn stats_command(corpus &String, filter &Filter) Int {
	chosen := select(corpus, filter)
	phases := ["parse", "check", "run", "test"]
	var by_phase = Map[String, Int]()
	by_phase.reserve(chosen.length())

	var by_tag = Map[String, Int]()
	var tag_names = List[String]()

	for fx in chosen {
		by_phase.add(fx.phase.clone(), count_of(by_phase, fx.phase) + 1)

		for tag in fx.tags {
			if not tag_names.contains(tag) {
				tag_names.append(tag.clone())
			}

			key := f"{tag}|{fx.phase}"
			by_tag.add(key.clone(), count_of(by_tag, key) + 1)
		}
	}

	tag_names.sort()
	print(f"{chosen.length()} fixtures")
	print(f"| tag | total | {phases.join(" | ")} |")
	print("|---|---:|---:|---:|---:|---:|")

	var row = f"| all | {chosen.length()} |"
	for phase in phases { row += f" {count_of(by_phase, phase)} |" }
	print(row)

	for tag in tag_names {
		var total = 0
		var cells = ""

		for phase in phases {
			n := count_of(by_tag, f"{tag}|{phase}")
			total += n
			cells += f" {n} |"
		}

		print(f"| {tag} | {total} |{cells}")
	}

	return 0
}

// The problems of one fixture's tags and its recorded expectation.
fn fixture_problems(fx &Fixture) List[String] {
	var problems = List[String]()
	if fx.tags.is_empty() {
		problems.append(f"{fx.id}: no tags")
	}
	for tag in fx.tags.filter(tag => not tag_allowed(tag)) {
		problems.append(f"{fx.id}: unknown tag {tag}")
	}
	if fx.phase == "parse" and fx.is_dir {
		problems.append(f"{fx.id}: parse fixtures must be single files")
	}
	if fx.secondary or not fx.inline.is_empty() { return problems }

	problems.extend(expectation_problems(fx))
	return problems
}

// The problems of the sidecar a fixture records its expectation in.
fn expectation_problems(fx &Fixture) List[String] {
	text := read_text(fx.sidecar)
	if text == "" { return [f"{fx.id}: no recorded expectation at {fx.sidecar}"] }

	document := parse(text).get_or(JsonValue.Null)
	if document == JsonValue.Null { return [f"{fx.id}: expectation is not JSON"] }

	var problems = List[String]()
	recorded := document.get("phase")
	if recorded == null or (recorded.as_string() or "") != fx.phase {
		problems.append(f"{fx.id}: expectation phase differs from fixture")
	}
	if document.get("expected") == null {
		problems.append(f"{fx.id}: expectation has no `expected` value")
	}
	return problems
}

// The `duplicate id` problems: two fixtures with the same id and phase.
fn duplicate_problems(fixtures &List[Fixture]) List[String] {
	var seen = Set[String]()
	seen.reserve(fixtures.length())

	var problems = List[String]()

	for fx in fixtures {
		key := f"{fx.id}|{fx.phase}"
		if seen.contains(key) { problems.append(f"{fx.id}: duplicate id") }
		seen.add(key)
	}

	return problems
}

// Expectation files that no fixture owns (outside project directories).
fn orphan_problems(corpus &String, sidecars &List[String]) List[String] {
	roots := project_roots(corpus)
	var problems = List[String]()

	for entry in glob(corpus, GlobOptions(patterns: within("*.expected.json"))).get_or(
		[]
	) {
		if roots.any(dir => entry.path.starts_with(dir)) { continue }
		if sidecars.contains(f"{corpus}/{entry.path}") { continue }

		problems.append(f"{entry.path}: expectation without a fixture")
	}

	return problems
}

// Problems with fixture metadata and expectation files, one per line.
fn lint_command(corpus &String) Int {
	everything := select(corpus, filter_of(parse_args([])))
	var problems = duplicate_problems(everything)
	for fx in everything {
		problems.extend(fixture_problems(fx))
	}

	known_ids := everything.map(fx => fx.id.clone())
	for id in candidate_ids(corpus).filter(id => not known_ids.contains(id)) {
		problems.append(f"{id}: no usable `// conform: phase=` header")
	}

	sidecars := everything.filter(
		fx => (not fx.secondary and fx.inline.is_empty() and not fx.is_dir)
	).map(fx => fx.sidecar.clone())
	problems.extend(orphan_problems(corpus, sidecars))
	for problem in problems { print(problem) }
	print(f"{everything.length()} fixtures, {problems.length()} problems")
	if problems.is_empty() { return 0 }

	return 1
}

// The text of a project directory's sources, for its import tier.
fn project_text(dir &String) String {
	var text = ""
	for entry in glob(dir, GlobOptions(patterns: ["**/*.ms", "ms.toml"])).get_or([]) {
		text += read_text(f"{dir}/{entry.path}") + "\n"
	}
	return text
}

// Rewrites the tier tag of one fixture from its imports; false when it already has it.
fn retag_one(fx &Fixture) Bool {
	meta_path := if fx.is_dir { f"{fx.path}/conform.meta" } else { fx.path.clone() }
	source := read_text(meta_path)
	if source == "" { return false }

	text := if fx.is_dir { project_text(fx.path) } else { source.clone() }
	var meta = parse_meta(source)
	var tags = meta.tags.filter(tag => not tag.starts_with("tier-")).map(
		tag => tag.clone()
	)
	tags.append(tier_of(imports_of(text)))
	tags.sort()

	unique := (0..tags.length()).filter(i => i == 0 or tags[i - 1] != tags[i]).map(
		i => tags[i].clone()
	)
	if unique == meta.tags { return false }

	meta.tags = unique

	var out = render_meta(meta)

	if not fx.is_dir {
		lines := source.split("\n")
		skipped := lines.take_while(line => line.starts_with("// conform:")).length()
		out += lines.drop(skipped).join("\n")
	}

	void write_file(meta_path, out, replace: true).wait().get()
	return true
}

fn retag_command(corpus &String) Int {
	changed := select(corpus, filter_of(parse_args([]))).count(fx => retag_one(fx))
	print(f"{changed} fixtures retagged")
	return 0
}

// What the command line asked for, or why it cannot be run: the exit status to stop
// with.
fn parse_command(words &List[String]) Int? {
	if words.is_empty() {
		print(USAGE)
		return 64
	}

	if words[0] == "--help" or words[0] == "help" {
		print(USAGE)
		return 0
	}

	return null
}

// Runs the corpus command `command`.
fn run_command(command, root, corpus &String, filter &Filter, args &Args) Int {
	if command == "list" { return list_command(corpus, filter) }
	if command == "stats" { return stats_command(corpus, filter) }
	if command == "lint" { return lint_command(corpus) }
	if command == "retag" { return retag_command(corpus) }
	if command == "diff" { return run_diff(root, corpus, filter, args) }
	if command == "fuzz-gen" { return fuzz_gen(root, corpus, args) }
	if command == "fuzz" { return fuzz(root, args) }
	if command == "harvest" { return harvest(root, corpus, args) }
	if command == "suite" { return run_suite(root, args) }

	print(f"conform: unknown command {command}; try --help")
	return 64
}

fn main() Int {
	words := args().map(word => word.clone())
	stop := parse_command(words)
	if stop != null { return stop }

	args := parse_args(words.drop(1))

	if args.problem != "" {
		print(f"conform: {args.problem}")
		return 64
	}

	if has(args, "help") {
		print(USAGE)
		return 0
	}

	root := working_directory().get()
	filter := filter_of(args)

	if filter.problem != "" {
		print(f"conform: {filter.problem}")
		return 64
	}

	return run_command(words[0], root, corpus_of(root, args), filter, args)
}
