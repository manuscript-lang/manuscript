// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run

// The conformance corpus replayed against an ms binary, in Manuscript: it reads each
// fixture's recorded expectation (<name>.expected.json beside a .ms file, or
// expected.json in a project directory with a conform.meta), observes the ms under test
// (tools/conform/observe.ms) and counts the fixtures whose observation equals the
// recorded one. The other corpus commands (list, stats, lint, retag, diff, fuzz-gen,
// fuzz, harvest) are tools/conform.ms.
//
// A check fixture may state its expectation as `// expect-error:` lines in its own
// header instead (tools/conform/expect.ms); `--record --inline` writes that form and
// removes the sidecar.
//
// `--record` writes each selected fixture's expectation from the ms under test instead of
// comparing (`--only-missing` keeps recorded ones, `--no-stable-check` skips the second
// observation, `--prune` deletes fixtures that cannot be recorded). MS names the ms
// under test (default .artifacts/build/ci/src/cli/ms). CONFORM_DIFF=1 prints each
// failure's expected and observed (first 2500 characters). CONFORM_BUILD_TYPE picks the
// build type of run and test (default Release). Fixtures tagged `aliasing` are left out
// of check, run and test as the gate does (`--exclude-tag aliasing`). Usage: ms run
// tools/conform-run.ms
// -- [--phase parse|check|run|test] [--jobs N] [fixture id substring ...] Prints
// `<phase>: passed/total` and one `FAIL <id>` line per difference.
import (
	Promise, promise from "@std/concurrency/promise.ms",
	JsonValue, StringifyOptions, stringify from "@std/data/json.ms",
	env_vars from "@std/os/env.ms",
	access, remove, write_file from "@std/os/fs.ms",
	RunOptions, args, run, working_directory from "@std/os/process.ms",
	system_info from "@std/os/system.ms",
	seconds from "@std/time.ms",

	proven from "./conform/batch.ms",
	Fixture, fixtures, read_text, text_of from "./conform/corpus.ms",
	render_phase, with_lines from "./conform/expect.ms",
	number, observe, same, text_value, without_member from "./conform/observe.ms",
	tool_ms from "./lib.ms",
)

// Observes each fixture of `chunk`: one `ok` or `FAIL <id>` line apiece.
fn sweep(ms, build_type &String, chunk &List[Fixture], detail Bool) List[String] {
	var lines = List[String]()
	cleared := proven(ms, chunk, build_type)

	for fx in chunk {
		if cleared.contains(fx.id) {
			lines.append("ok")
			continue
		}

		observed := observe(ms, fx, build_type)

		if matches(fx, observed) {
			lines.append("ok")
		} else if detail {
			lines.append(
				f"FAIL {fx.id}\n  expected: {wanted(fx)}\n  observed: {seen(fx, observed)}"
			)
		} else {
			lines.append(f"FAIL {fx.id}")
		}
	}

	return lines
}

// Whether `observed` is what `fx` expects: the expectation lines of its header, or its
// recorded sidecar.
fn matches(fx &Fixture, observed &JsonValue) Bool {
	if fx.secondary { return stringify(observed).get() == "{\"clean\":true}" }
	if fx.inline.is_empty() { return same(fx.expected, recorded_form(observed)) }

	return render_phase(fx.phase, observed) == fx.inline
}

fn wanted(fx &Fixture) String {
	if fx.secondary and fx.phase == "parse" { return "{\"clean\":true}" }
	if fx.inline.is_empty() { return clipped(fx.expected) }

	return fx.inline.join("\n          ")
}

fn seen(fx &Fixture, observed &JsonValue) String {
	if fx.secondary and fx.phase == "parse" {
		return (
			(observed.get("detail") or JsonValue.Null).as_string().clone()
			or clipped(observed)
		)
	}
	if fx.inline.is_empty() { return clipped(observed) }

	var lines = render_phase(fx.phase, observed)
	lines.extend(failures(observed))
	return lines.join("\n          ")
}

// The name and failure text of each failed test of an observed `ms test`, so a report
// names the test and the cause.
fn failures(observed &JsonValue) List[String] {
	report := observed.get("report") or JsonValue.Null
	var lines = List[String]()

	for one in (report.get("tests") or JsonValue.Null).as_list() or [] {
		text := (one.get("failure") or JsonValue.Null).as_string() or ""
		if text.is_empty() { continue }

		name := (one.get("name") or JsonValue.Null).as_string() or ""
		lines.append(f"failure: {name}: {text}")
	}

	return lines
}

// An observation as a sidecar records it: `unchanged` is only for inline expectations.
fn recorded_form(observed &JsonValue) JsonValue {
	return without_member(observed, "unchanged")
}

// The first 2500 characters of a value, for `CONFORM_DIFF=1` failure reports.
fn clipped(value &JsonValue) String {
	text := stringify(value).get()
	if text.length() <= 2500 { return text.clone() }

	return f"{text.slice(0, 2500)}..."
}

// The text of `ms --version`, stored in each expectation for provenance.
fn oracle_version(ms &String) String {
	result := run(ms, ["--version"], RunOptions(timeout: seconds(30))).wait()
	if out := result { return text_of(out.stdout).trim().clone() }

	return ""
}

// Why `observed` cannot be recorded, or "".
fn unrecordable(observed &JsonValue) String {
	for key in ["harness_error", "spawn_error", "timed_out", "unparsable_json"] {
		if observed.get(key) != null { return f"observation has {key}" }
	}

	report := observed.get("report")
	if report != null {
		if report.get("unparsable_json") != null { return "ms test did not print JSON" }
	}
	return ""
}

// What recording needs besides the fixtures: the ms and build type, the oracle's
// version to store, and the flags.
type Recording {
	ms, build_type, version String
	stable, only_missing, prune, inline Bool
}

// Whether `fx` keeps its recorded expectation.
fn is_kept(rec &Recording, fx &Fixture) Bool {
	if fx.secondary { return true }
	return (
		rec.only_missing and (not fx.inline.is_empty() or access(fx.sidecar, 0).is_ok())
	)
}

// Why `fx` cannot be recorded from `first`, or "": a failed observation, or one that
// differs from the next.
fn rejection(rec &Recording, fx &Fixture, first &JsonValue) String {
	why := unrecordable(first)
	if why != "" { return why }
	if (
		rec.stable and not fx.deterministic
		and not same(first, observe(rec.ms, fx, rec.build_type))
	) {
		return "unstable between runs"
	}

	return ""
}

// Writes the expectation into the fixture's own header (`conform.meta` for a
// directory), observing a parse or check expectation again until lines added after the
// program no longer move a diagnostic reported at the end of the file.
fn record_inline(rec &Recording, fx &Fixture, first &JsonValue) String {
	target := if fx.is_dir { f"{fx.path}/conform.meta" } else { fx.path.clone() }
	var expectation = render_phase(fx.phase, first)
	current := read_text(target)
	var text = with_lines(current, expectation)
	var rounds = 0
	positional := fx.phase == "check" or fx.phase == "parse"

	while positional and not fx.is_dir and text != current and rounds < 3 {
		void write_file(target, text, replace: true).wait().get()

		again := render_phase(fx.phase, observe(rec.ms, fx, rec.build_type))
		if again == expectation { break }

		expectation = again.clone()
		text = with_lines(text, expectation)
		rounds += 1
	}

	if text == current { return "same" }

	void write_file(target, text, replace: true).wait().get()
	void remove(fx.sidecar)
	return "wrote"
}

// Writes the expectation into the sidecar beside the fixture.
fn record_sidecar(rec &Recording, fx &Fixture, first &JsonValue) String {
	var document = Map[String, JsonValue]()
	document.add("format", number(1))
	document.add("phase", text_value(fx.phase))
	document.add("oracle", text_value(rec.version))
	document.add("expected", recorded_form(first))

	text := (
		stringify(JsonValue.ObjectValue(document), StringifyOptions(indent: 2)).get()
		+ "\n"
	)
	if read_text(fx.sidecar) == text { return "same" }

	void write_file(fx.sidecar, text, replace: true).wait().get()
	return "wrote"
}

// The report line of recording `fx`: `wrote`, `same`, `kept` or `REJECT <id>: <why>`.
fn record_one(rec &Recording, fx &Fixture) String {
	if is_kept(rec, fx) { return "kept" }

	first := observe(rec.ms, fx, rec.build_type)
	rejected := rejection(rec, fx, first)

	if rejected != "" {
		if rec.prune { void remove(fx.path, recursive: true) }
		if rec.prune and not fx.is_dir { void remove(fx.sidecar) }
		return f"REJECT {fx.id}: {rejected}"
	}

	if rec.inline or not fx.inline.is_empty() { return record_inline(rec, fx, first) }

	return record_sidecar(rec, fx, first)
}

// Records each fixture of `chunk`: one `wrote`, `same`, `kept` or `REJECT <id>: <why>`
// line apiece.
fn record_chunk(rec &Recording, chunk &List[Fixture]) List[String] {
	return chunk.map(fx => record_one(rec, fx))
}

// What the command line asked for.
type Request {
	phase String
	jobs UInt
	recording, only_missing, stable, prune, inline Bool
	filters List[String]
}

// Sets the flag `word` names; false when it is not a flag.
fn apply_flag(var request &Request, word &String) Bool {
	if word == "--record" { request.recording = true }
	else if word == "--only-missing" { request.only_missing = true }
	else if word == "--no-stable-check" { request.stable = false }
	else if word == "--prune" { request.prune = true }
	else if word == "--inline" { request.inline = true }
	else { return false }

	return true
}

fn parse_request(words &List[String], cpus UInt) Request {
	var request = Request(
		phase: "parse", jobs: if cpus > 8 { 8 } else { cpus }, recording: false,
		only_missing: false, stable: true, prune: false, inline: false, filters: []
	)
	var at UInt = 0

	while at < words.length() {
		word := words[at].clone()
		at += 1

		value := if at < words.length() { words[at].clone() } else { "" }

		if word == "--phase" {
			request.phase = value
			at += 1
		} else if word == "--jobs" {
			parsed := value.parse_int()
			if parsed != null { request.jobs = parsed.to_uint64() or request.jobs }
			at += 1
		} else if not apply_flag(request, word) {
			request.filters.append(word)
		}
	}

	return request
}

// `items` dealt to `count` chunks round-robin. A promise reads its captures until it is
// dropped, so the chunks outlive the loop that starts them.
fn dealt(items &List[Fixture], count UInt) List[List[Fixture]] {
	return (0..count).map(
		worker => (0..items.length()).filter(
			index => index % count == worker
		).map(index => items[index].clone())
	)
}

// Counts a record line under its outcome; a rejection is printed too.
fn count_line(var counts &Map[String, Int], line &String) Void {
	key := if line.starts_with("REJECT") { "rejected" } else { line.clone() }
	if key == "rejected" { print(line) }
	counts.add(key.clone(), (counts.get(key) or 0) + 1)
}

// Records `chunks` in parallel and prints the counts; nonzero when a fixture is
// rejected.
fn record_all(rec &Recording, chunks &List[List[Fixture]], phase &String) Int {
	// A promise keeps what it captures, so each one gets its own copy.
	var recorders = List[Promise[List[String]]](reserve: chunks.length())

	for chunk in chunks {
		mine := chunk.clone()
		own := rec.clone()
		recorders.append(promise(() => ok(record_chunk(own, mine))))
	}

	var counts = Map[String, Int]()
	for task in recorders {
		for line in task.wait().get_or(List[String]()) { count_line(counts, line) }
	}
	print(
		f"{phase}: wrote {(counts.get("wrote") or 0)}, same {(counts.get("same") or 0)}, kept {(counts.get("kept") or 0)}, rejected {(counts.get("rejected") or 0)}"
	)
	return if (counts.get("rejected") or 0) > 0 { 1 } else { 0 }
}

// Replays `chunks` in parallel and prints each failure; the number of fixtures that
// pass.
fn replay_all(ms, build_type &String, chunks &List[List[Fixture]], detail Bool) UInt {
	var tasks = List[Promise[List[String]]](reserve: chunks.length())

	for chunk in chunks {
		tool := ms.clone()
		kind := build_type.clone()
		mine := chunk.clone()
		tasks.append(promise(() => ok(sweep(tool, kind, mine, detail))))
	}

	var passed UInt = 0

	for task in tasks {
		for line in task.wait().get_or(List[String]()) {
			if line == "ok" {
				passed += 1
			} else {
				print(line)
			}
		}
	}

	return passed
}

fn main() Int {
	root := working_directory().get()

	// One fixture per processor, at most 8: every fixture builds with clang-sized
	// tools, so more jobs than processors stretch each one's wall time past its timeout
	// on a loaded 4-core runner.
	request := parse_request(args().map(word => word.clone()), system_info().cpu_count)
	phase := request.phase.clone()

	if not ["parse", "check", "run", "test"].contains(phase) {
		print(f"conform-run: unknown phase {phase}")
		return 64
	}

	ms := tool_ms(root)
	env := env_vars().get_or(Map[String, String]())
	build_type := (env.get("CONFORM_BUILD_TYPE") or "Release").clone()
	chosen := fixtures(f"{root}/tests", phase, request.filters).filter(
		fx => phase == "parse" or request.recording or not fx.tags.contains(
			"aliasing"
		)
	)
	chunks := dealt(chosen, if request.jobs < 1 { 1 } else { request.jobs })

	if request.recording {
		rec := Recording(
			ms: ms.clone(), build_type: build_type.clone(), version: oracle_version(ms),
			stable: request.stable, only_missing: request.only_missing,
			prune: request.prune, inline: request.inline
		)
		return record_all(rec, chunks, phase)
	}

	passed := replay_all(ms, build_type, chunks, env.get("CONFORM_DIFF") != null)
	print(f"{phase}: {passed}/{chosen.length()}")
	if passed != chosen.length() { return 1 }

	return 0
}
