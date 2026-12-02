// ms: allow_effect std.fs.read

// Test selection, the environment the runtime test runner reads, and the report
// `ms1 test` prints from the runner's records, as src/cli/test_run.c and test_records.c
// do.
import (
	bit_and,
	bit_xor,
	shift_right_unsigned,
	wrapping_add,
	wrapping_multiply from "@std/math/math.ms",
	compile from "@std/regex.ms",
	parse_duration from "@std/time.ms",

	TestDocument, TestEntry, TestSummary from "./report_json.ms",
	render from "@tooling/json_document.ms",
)

export type TestOptions {
	file, build_type String
	json, list, verbose, watch Bool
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
}

// The JSON result of a run (format 1).
fn TestReport.json(file String, repeat, exit_code Int) String {
	return render(
		TestDocument(
			repeat,
			1,
			file.clone(),
			self.entries.clone(),
			TestSummary(
				self.available,
				self.total,
				self.passed,
				self.failed,
				self.skipped,
				self.not_run,
				0,
			),
			true,
			exit_code,
			self.summary.clone(),
			[],
			if self.reason.is_empty() { null } else { self.reason.clone() },
		)
	)
}

// The indices of the tests the options select, in order.
export fn select_tests(names List[String], options TestOptions) List[Int]! {
	var out = List[Int]()
	for wanted in options.test {
		if not names.contains(wanted) {
			return error(
				Error(
					f"unknown test \"{wanted}\"; use --list to find full module::name identities",
					kind: "EINVAL",
				)
			)
		}
	}

	for k in 0..names.length() {
		name := names[k].clone()
		if not options.filter.is_empty() and not name.contains(
			options.filter
		) { continue }
		if not options.test.is_empty() and not options.test.contains(
			name
		) { continue }
		if not options.match.is_empty() and not compile(options.match)?.matches(
			name
		) { continue }
		if not options.exclude.is_empty() and compile(options.exclude)?.matches(
			name
		) { continue }

		out.append(k)
	}

	return ok(out)
}

fn count_text(flag, text String) Int! {
	count := text.parse_int()
	if count == null or count < 0 {
		return error(
			Error(
				f"--{flag} expects a whole number, got {text}",
				kind: "EINVAL",
			)
		)
	}

	return ok(count)
}

// The variables the test runner reads: the selection, the timeout (60s unless fuzzing
// or given; 0 disables), and the property-test settings.
export fn test_environment(
	options TestOptions,
	narrowed Bool,
	selected List[Int],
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
		env.add("MS_TEST_RUNS", f"{count_text("runs", options.runs)?}")
	}
	if not options.seed.is_empty() {
		env.add("MS_TEST_SEED", f"{count_text("seed", options.seed)?}")
	}
	return ok(env)
}

fn test_json(index Int, name String, nanos Int, status, failure String) TestEntry {
	return TestEntry(
		index,
		nanos,
		name.clone(),
		status.clone(),
		if failure.is_empty() { null } else { failure.clone() },
	)
}

// The report of a run: `selected` are the test indices in the order to report them,
// `run_text` the runner's records and `printed` what the tests wrote to standard
// output. With `fail_fast` the report stops at the first failure and the rest count as
// not run.
export fn report_tests(
	names List[String],
	selected List[Int],
	run_text,
	printed String,
	verbose,
	fail_fast Bool,
) TestReport {
	outcomes := parse_test_records(run_text, names.length())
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
		} else {
			failed += 1

			why := if outcome.status.is_empty() { "the test reported no result" } else { failure }
			lines.append(f"FAIL {name}: {why}")
			entries.append(test_json(idx, name, outcome.nanos, "failed", why))
		}
	}

	for fault in test_faults(run_text) {
		failed += 1
		lines.append(f"FAIL {fault}")
	}

	var summary_line = f"{selected.length() - not_run} tests, {failed} failed"
	if skipped > 0 { summary_line = f"{summary_line}, {skipped} skipped" }
	if not_run > 0 { summary_line = f"{summary_line}, {not_run} not run" }
	summary_line = f"{summary_line}\n"

	shown := if lines.is_empty() { summary_line.clone() } else { f"{lines.join("\n")}\n{summary_line}" }
	return TestReport(
		text: f"{printed}{shown}",
		summary: shown,
		reason: "",
		entries: entries,
		failed: failed,
		total: selected.length(),
		passed: passed,
		skipped: skipped,
		not_run: not_run,
		available: names.length(),
	)
}

// The plan order under `--shuffle seed`: the same seeded shuffle as
// src/cli/test_document.c.
export fn shuffle_plan(plan List[Int], seed Int) List[Int] {
	var order = plan.clone()
	var state = bit_xor(seed, -7046029254386353131)
	var i = order.length() - 1

	while i >= 1 {
		state = wrapping_add(state, -7046029254386353131)

		var z = state
		z = wrapping_multiply(
			bit_xor(z, shift_right_unsigned(z, 30)),
			-4658895280553007687,
		)
		z = wrapping_multiply(
			bit_xor(z, shift_right_unsigned(z, 27)),
			-7723592293110705685,
		)
		z = bit_xor(z, shift_right_unsigned(z, 31))

		bound := i + 1

		// z as an unsigned number, modulo bound.
		at := (shift_right_unsigned(z, 1) % bound * 2 + bit_and(z, 1)) % bound
		held := order[i]
		order[i] = order[at]
		order[at] = held
		i -= 1
	}

	return order
}

// The records of a run, by test index: records separate fields with U+0001, so a test's
// `MSTEST` header is followed by its message and its site.
fn parse_test_records(text String, count Int) List[TestOutcome] {
	var outcomes = (0..count).map(
		_i => TestOutcome(status: "", message: "", site: "", nanos: 0)
	)
	pieces := text.split("\u{1}")
	var at = 0

	while at < pieces.length() {
		head := pieces[at].split(" ")
		at += 1
		if head.length() < 4 or head[0] != "MSTEST" { continue }
		if at + 1 >= pieces.length() { break }

		index := head[1].parse_int() or (-1)
		if index < 0 or index >= count { continue }

		outcomes[index] = TestOutcome(
			status: head[2].clone(),
			message: pieces[at].replace("\u{2}", "\n"),
			site: pieces[at + 1].trim_end().clone(),
			nanos: head[3].parse_int() or 0,
		)
		at += 2
	}

	return outcomes
}

// The fault messages of files whose tests faulted.
fn test_faults(text String) List[String] {
	var faults = List[String]()
	pieces := text.split("\u{1}")

	for at in 0..pieces.length() {
		if not pieces[at].starts_with(
			"MSFAULT "
		) or at + 1 >= pieces.length() { continue }

		faults.append(pieces[at + 1].trim_end().replace("\u{2}", "\n"))
	}

	return faults
}

// The result of a run that has no tests to run: the note, then the empty count.
export fn empty_report(available Int) TestReport {
	note := "no test blocks found: add test blocks to test.ms or *_test.ms files in the project, or pass a .ms file\n"
	counts := "0 tests, 0 failed\n"
	return TestReport(
		text: f"{note}{counts}",
		summary: f"{note}{counts}",
		reason: "no_tests",
		entries: [],
		failed: 0,
		total: 0,
		passed: 0,
		skipped: 0,
		not_run: 0,
		available: available,
	)
}
