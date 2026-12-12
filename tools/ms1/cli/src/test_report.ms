// ms: allow_effect std.fs.read

// Test selection, the environment the runtime test runner reads, and the report
// `ms1 test` prints from the runner's records, as src/cli/test_run.c and test_records.c
// do.
import (
	Bytes from "@std/bytes.ms",
	wrapping_add, wrapping_multiply from "@std/math/bits.ms",
	compile from "@std/regex.ms",
	parse_duration from "@std/time.ms",

	JsonDiag, TestDocument, TestEntry, TestSummary from "./report_json.ms",
	JsonPos from "@tooling/json_document.ms",
	json_pretty_ordered from "@tooling/json_out.ms",
)

export type TestOptions {
	file, build_type String
	json, list, verbose Bool
	filter, timeout, exclude, runs, seed, fuzz, repeat, shuffle String
	match String
	test List[String]
	link, args List[String]
	fail_fast, static Bool
}

// What the runner recorded for one test.
type TestOutcome {
	status, message, site String
	nanos Int
}

// One run's results: the text `ms test` prints and the pieces of its JSON form.
export type TestReport {
	text, summary, reason String
	entries List[TestEntry]
	failed, total, passed, skipped, not_run, available Int
	// False when the run stopped before any test ran, with `problems` saying why.
	completed Bool = true
	listed Bool = false
	problems List[JsonDiag] = []
}

// The members of the document, in the order `ms test --json` of C writes them.
fn document_order() List[String] {
	return [
		"listed", "repeat", "shuffle_seed", "format", "source_root", "tests", "summary",
		"completed", "exit_code", "reason", "stdout", "diagnostics"
	]
}

// The JSON result of a run (format 1).
fn TestReport.json(file &String, repeat, exit_code Int) String {
	return json_pretty_ordered(
		TestDocument(
			1,
			file.clone(),
			self.entries.clone(),
			TestSummary(
				self.available, self.total, self.passed, self.failed, self.skipped,
				self.not_run, 0
			),
			self.completed,
			exit_code,
			self.summary.clone(),
			self.problems.clone(),
			if self.reason.is_empty() { null } else { self.reason.clone() },
			if self.listed { true } else { null },
			if repeat > 0 { repeat } else { null },
		),
		document_order(),
	).get()
}

// The indices of the tests the options select, in order.
export fn select_tests(names &List[String], options &TestOptions) List[Int]! {
	return select_names(
		names, options.test, options.filter, options.match, options.exclude, "test"
	)
}

// The indices of the names that pass the selection: `only` lists exact names, `filter`
// is a substring, and `pattern` and `exclude` are regular expressions. `noun` words the
// error for an exact name that does not exist.
export fn select_names(
	names, only &List[String], filter, pattern, exclude, noun &String
) List[Int]! {
	var out = List[Int]()
	for wanted in only {
		if not names.contains(wanted) {
			return error(Error(
				f"unknown {noun} \"{wanted}\"; use --list to find full module::name identities",
				kind: "EINVAL",
			))
		}
	}

	for k in 0..names.length().to_int_wrapping() {
		name := names[k].clone()
		if not filter.is_empty() and not name.contains(filter) { continue }
		if not only.is_empty() and not only.contains(name) { continue }
		if not pattern.is_empty() and not compile(pattern)?.matches(name) { continue }
		if not exclude.is_empty() and compile(exclude)?.matches(name) { continue }

		out.append(k)
	}

	return ok(out)
}

// The first option of `options` whose value is unusable, as the message `ms test`
// refuses it with.
export fn option_problem(options &TestOptions) String? {
	if not options.timeout.is_empty() and parse_duration(options.timeout).is_error() {
		return f"invalid --timeout \"{options.timeout}\"; use a duration such as 30s or 2m, or 0 to disable"
	}

	if not options.fuzz.is_empty() {
		fuzz := parse_duration(options.fuzz)
		if fuzz.is_error() or fuzz.get().nanos <= 0 {
			return f"invalid --fuzz \"{options.fuzz}\"; use a positive duration such as 30s or 5m"
		}
	}

	if not options.shuffle.is_empty() and options.shuffle.parse_int() == null {
		return "invalid --shuffle; use an integer seed"
	}
	if not options.repeat.is_empty() and (options.repeat.parse_int() or 0) < 1 {
		return "invalid --repeat; use a positive integer"
	}
	if not options.runs.is_empty() and (options.runs.parse_int() or 0) < 1 {
		return "invalid --runs; use a positive integer"
	}
	if not options.seed.is_empty() and options.seed.parse_int() == null {
		return "invalid --seed; use an integer seed"
	}

	return null
}

// The variables the test runner reads: the selection, the timeout (60s unless fuzzing
// or given; 0 disables), and the property-test settings.
export fn test_environment(
	options &TestOptions, narrowed Bool, selected &List[Int]
) Map[String, String]! {
	var env = Map[String, String]()
	if narrowed {
		env.add("MS_TEST_SELECT", selected.map(k => f"{k}").join(","))
	}

	if options.timeout.is_empty() and options.fuzz.is_empty() {
		env.add("MS_TEST_TIMEOUT_NS", "60000000000")
	} else if not options.timeout.is_empty() {
		nanos := parse_duration(options.timeout)?.nanos
		if nanos > 0 {
			env.add("MS_TEST_TIMEOUT_NS", f"{nanos}")
		}
	}

	if not options.fuzz.is_empty() {
		env.add("MS_TEST_FUZZ_MS", f"{parse_duration(options.fuzz)?.nanos / 1000000}")
	}
	if not options.runs.is_empty() {
		env.add("MS_TEST_RUNS", options.runs.clone())
	}
	if not options.seed.is_empty() {
		env.add("MS_TEST_SEED", options.seed.clone())
	}
	return ok(env)
}

fn test_json(index Int, name &String, nanos Int, status, failure &String) TestEntry {
	return TestEntry(
		index, nanos, name.clone(), status.clone(),
		if failure.is_empty() { null } else { failure.clone() }
	)
}

// The report of a run: `selected` are the test indices in the order to report them,
// `run_text` the runner's records and `printed` what the tests wrote to standard
// output. With `fail_fast` the report stops at the first failure and the rest count as
// not run.
export fn report_tests(
	names &List[String], selected &List[Int], run_text, printed &String, verbose,
	fail_fast Bool
) TestReport {
	outcomes := parse_test_records(run_text, names.length().to_int_wrapping())
	started_file := parse_test_starts(run_text, names.length().to_int_wrapping())
	file_faults := parse_file_faults(run_text)
	var consumed_faults = Set[Int]()
	var passed = 0
	var failed = 0
	var skipped = 0
	var not_run = 0
	var entries = List[TestEntry]()
	var lines = List[String]()

	for idx in selected {
		name := names[idx].clone()

		if fail_fast and failed > 0 {
			not_run += 1
			entries.append(test_json(idx, name, 0, "not_run", ""))
			continue
		}

		outcome := outcomes[idx]
		if verbose {
			lines.append(f"RUN {name}")
		}

		failure := if outcome.site.is_empty() {
			outcome.message.clone()
		} else {
			f"{outcome.message}\n  at {outcome.site}"
		}

		if outcome.status == "pass" {
			passed += 1
			if verbose {
				lines.append(f"PASS {name}")
			}
			entries.append(test_json(idx, name, outcome.nanos, "passed", ""))
		} else if outcome.status == "skip" {
			skipped += 1
			if verbose {
				lines.append(f"SKIP {name}")
			}
			entries.append(test_json(idx, name, outcome.nanos, "skipped", ""))
		} else if outcome.status.is_empty() {
			fidx := started_file[idx]

			if fidx >= 0 and file_faults.contains(fidx) {
				fmsg := file_faults[fidx]
				failed += 1
				consumed_faults.add(fidx)
				lines.append(f"FAIL {name}: {fmsg}")
				entries.append(
					test_json(
						idx, name, outcome.nanos, "failed", fmsg.clone()
					)
				)
			} else if not file_faults.is_empty() {
				not_run += 1
				entries.append(test_json(idx, name, 0, "not_run", ""))
			} else {
				failed += 1

				why := "the test reported no result"
				lines.append(f"FAIL {name}: {why}")
				entries.append(test_json(idx, name, outcome.nanos, "failed", why))
			}
		} else {
			failed += 1
			lines.append(f"FAIL {name}: {failure}")
			entries.append(test_json(idx, name, outcome.nanos, "failed", failure))
		}
	}

	for entry in file_faults {
		if consumed_faults.contains(entry.key) { continue }

		failed += 1
		lines.append(f"FAIL {entry.value}")
	}

	var summary_line = f"{selected.length().to_int_wrapping() - not_run} tests, {failed} failed"
	if skipped > 0 { summary_line = f"{summary_line}, {skipped} skipped" }
	if not_run > 0 { summary_line = f"{summary_line}, {not_run} not run" }
	summary_line = f"{summary_line}\n"

	shown := if lines.is_empty() { summary_line.clone() } else { f"{lines.join("\n")}\n{summary_line}" }
	return TestReport(
		text: f"{printed}{shown}", summary: shown, reason: "", entries: entries,
		failed: failed, total: selected.length().to_int_wrapping(), passed: passed,
		skipped: skipped, not_run: not_run, available: names.length().to_int_wrapping()
	)
}

// The plan order under `--shuffle seed`: the same seeded shuffle as
// src/cli/test_document.c.
export fn shuffle_plan(plan &List[Int], seed Int) List[Int] {
	var order = plan.clone()
	var state = seed ^ (-7046029254386353131)
	var i = order.length().to_int_wrapping() - 1

	while i >= 1 {
		state = wrapping_add(state, -7046029254386353131)

		var z = state
		z = wrapping_multiply(z ^ (z >>> 30), -4658895280553007687)
		z = wrapping_multiply(z ^ (z >>> 27), -7723592293110705685)
		z = z ^ (z >>> 31)

		bound := i + 1

		// z as an unsigned number, modulo bound.
		at := ((z >>> 1) % bound * 2 + (z & 1)) % bound
		held := order[i]
		order[i.to_uint64_wrapping()] = order[at]
		order[at.to_uint64_wrapping()] = held
		i -= 1
	}

	return order
}

// The records of a run, by test index: records separate fields with U+0001, so a test's
// `MSTEST` header is followed by its message and its site.
fn parse_test_records(text &String, count Int) List[TestOutcome] {
	var outcomes = (0..count).map(
		_i => TestOutcome(status: "", message: "", site: "", nanos: 0)
	)
	pieces := text.split("\u{1}")
	var at = 0

	while at < pieces.length().to_int_wrapping() {
		head := pieces[at].split(" ")
		at += 1
		if head.length() < 4 or head[0] != "MSTEST" { continue }
		if at + 1 >= pieces.length().to_int_wrapping() { break }

		index := head[1].parse_int() or (-1)
		if index < 0 or index >= count { continue }

		outcomes[index.to_uint64_wrapping()] = TestOutcome(
			status: head[2].clone(), message: pieces[at].replace("\u{2}", "\n"),
			site: pieces[at + 1].trim_end().clone(), nanos: head[3].parse_int() or 0
		)
		at += 2
	}

	return outcomes
}

// Maps each test index to the file index reported by `MSSTART <index> <file>`, or -1.
fn parse_test_starts(text &String, count Int) List[Int] {
	var started = (0..count).map(_i => -1)
	pieces := text.split("\u{1}")

	for piece in pieces {
		if not piece.starts_with("MSSTART ") { continue }

		head := piece.trim_end().split(" ")
		if head.length() < 3 { continue }

		index := head[1].parse_int() or (-1)
		file := head[2].parse_int() or (-1)
		if index >= 0 and index < count and file >= 0 {
			started[index.to_uint64_wrapping()] = file
		}
	}

	return started
}

// Maps each faulted file index from `MSFAULT <file>\x01<message>` to its fault message.
fn parse_file_faults(text &String) Map[Int, String] {
	var faults = Map[Int, String]()
	pieces := text.split("\u{1}")

	for at in 0..pieces.length().to_int_wrapping() {
		if (
			not pieces[at].starts_with("MSFAULT ")
			or at + 1 >= pieces.length().to_int_wrapping()
		) {
			continue
		}

		head := pieces[at].trim_end().split(" ")
		if head.length() < 2 { continue }

		file := head[1].parse_int() or (-1)
		if file < 0 { continue }

		faults[file] = pieces[at + 1].trim_end().replace("\u{2}", "\n")
	}

	return faults
}

// The message of the first fault a run recorded (`MSFAULT`), or null: what `ms bench`
// says of a bench that faulted before it reported statistics. A bench runs in a process
// of its own, so there is one faulting file at most.
export fn first_fault(raw &Bytes) String? {
	faults := parse_file_faults(decode_test_records(raw))
	for entry in faults { return entry.value.clone() }
	return null
}

// The result of a run that has no tests to run: the note, then the empty count.
export fn empty_report(available Int) TestReport {
	note := "no test blocks found: add test blocks to test.ms or *_test.ms files in the project, or pass a .ms file\n"
	counts := "0 tests, 0 failed\n"
	return TestReport(
		text: f"{note}{counts}", summary: f"{note}{counts}", reason: "no_tests",
		entries: [], failed: 0, total: 0, passed: 0, skipped: 0, not_run: 0,
		available: available
	)
}

// The result of a selection that matches no test.
export fn no_match_report(available Int) TestReport {
	text := f"no tests match selection ({available} tests available); use --list to find full module::name identities\n"
	return TestReport(
		text: text.clone(), summary: text.clone(), reason: "no_match", entries: [],
		failed: 0, total: 0, passed: 0, skipped: 0, not_run: 0, available: available
	)
}

// The result of `--list`: the selected tests, none run.
export fn listing_report(names &List[String], selected &List[Int]) TestReport {
	listing := selected.map(k => f"{names[k]}\n").join("")
	entries := (0..selected.length().to_int_wrapping()).map(
		i => test_json(i, names[selected[i]], 0, "not_run", "")
	)
	return TestReport(
		text: listing.clone(), summary: listing.clone(), reason: "listed", listed: true,
		entries: entries, failed: 0, total: selected.length().to_int_wrapping(),
		passed: 0, skipped: 0, not_run: selected.length().to_int_wrapping(),
		available: names.length().to_int_wrapping()
	)
}

// The result of a selection that names a test that does not exist.
export fn unknown_test_report(message &String) TestReport {
	problem := JsonDiag("MST001", "execution", message.clone(), JsonPos("", 0, 0, 0))
	return TestReport(
		text: "", summary: "", reason: "no_match", completed: false,
		problems: [problem], entries: [], failed: 0, total: 0, passed: 0, skipped: 0,
		not_run: 0, available: 0
	)
}

// The result of a program that did not compile: no test ran.
export fn compile_failed_report(problems &List[JsonDiag]) TestReport {
	return TestReport(
		text: "", summary: "", reason: "compile_error", completed: false,
		problems: problems.clone(), entries: [], failed: 0, total: 0, passed: 0,
		skipped: 0, not_run: 0, available: 0
	)
}

// Decodes the control lines (`MSTEST`, `MSFAULT`, `MSSTART`) from `MS_TEST_RESULTS`,
// skipping the raw byte payloads of `MSOUT <key> <bytes>` records so binary test
// stdout does not invalidate UTF-8 decoding of the rest of the file.
export fn decode_test_records(raw &Bytes) String {
	var lines = List[String]()
	n := raw.length()
	var pos = 0

	while pos < n.to_int_wrapping() {
		var end = pos
		while end < n.to_int_wrapping() and raw[end] != 10 { end += 1 }

		chunk := raw.slice(pos.to_uint64_wrapping(), end.to_uint64_wrapping())
		line := if chunk.is_ok() { chunk.get().decode_utf8() or "" } else { "" }
		pos = if end < n.to_int_wrapping() { end + 1 } else { n.to_int_wrapping() }

		if line.starts_with("\u{0001}MSOUT ") {
			parts := line.split(" ")

			if parts.length() >= 3 {
				sz := parts[2].parse_int() or 0
				if sz > 0 {
					pos = if pos + sz + 1 <= n.to_int_wrapping() { pos + sz + 1 } else { n.to_int_wrapping() }
				}
			}

			continue
		}

		if not line.is_empty() { lines.append(line) }
	}

	return lines.join("\n")
}
