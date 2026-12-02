// ms: allow_effect std.fs.read

// Test selection, the environment the runtime test runner reads, and the report
// `ms1 test` prints from the runner's records, as src/cli/test_run.c and test_records.c
// do.
import (
	compile from "@std/regex.ms",
	parse_duration from "@std/time.ms",

	json_escape from "./check_file.ms",
)

export type TestOptions {
	file, build_type String
	json, list, verbose Bool
	filter, timeout, exclude, runs, seed, fuzz, repeat String
	link, args List[String]
}

// What the runner recorded for one test.
type TestOutcome {
	status, message, site String
	nanos Int
}

// One run's results: the text `ms test` prints and the pieces of its JSON form.
export type TestReport {
	text, summary String
	entries List[String]
	failed, total, passed, skipped Int
}

// The JSON result of a run (format 1).
fn TestReport.json(file String, repeat, exit_code Int) String {
	body := if self.entries.is_empty() {
		"[]"
	} else {
		f"[\n{self.entries.join(",\n")}\n  ]"
	}
	shown := self.summary
	return f"\{\n  \"repeat\": {repeat},\n  \"format\": 1,\n  \"source_root\": \"{json_escape(file)}\",\n  \"tests\": {body},\n  \"summary\": \{\"available\": {self.total}, \"selected\": {self.total}, \"passed\": {self.passed}, \"failed\": {self.failed}, \"skipped\": {self.skipped}, \"not_run\": 0, \"duration_ns\": 0\},\n  \"completed\": true,\n  \"exit_code\": {exit_code},\n  \"stdout\": \"{json_escape(shown)}\",\n  \"diagnostics\": []\n\}"
}

// The indices of the tests the options select, in order.
export fn select_tests(names List[String], options TestOptions) List[Int]! {
	var out = List[Int]()

	for k in 0..names.length() {
		name := names[k].clone()
		if not options.filter.is_empty() and not name.contains(
			options.filter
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

fn test_json(index Int, name String, nanos Int, status, failure String) String {
	tail := if failure.is_empty() { "" } else { f", \"failure\": \"{json_escape(failure)}\"" }
	return f"    \{\"index\": {index}, \"duration_ns\": {nanos}, \"name\": \"{json_escape(name)}\", \"status\": \"{status}\"{tail}\}"
}

// The report of a run: `selected` are the test indices that ran, `run_text` the
// runner's records and `printed` what the tests wrote to standard output.
export fn report_tests(
	names List[String],
	selected List[Int],
	run_text,
	printed String,
	verbose Bool,
) TestReport {
	outcomes := parse_test_records(run_text, names.length())
	var passed = 0
	var failed = 0
	var skipped = 0
	var entries = List[String]()
	var lines = List[String]()

	for idx in selected {
		outcome := outcomes[idx]
		name := names[idx].clone()
		if verbose {
			lines.append(f"RUN {name}")
		}
		if outcome.status.is_empty() { continue }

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
			lines.append(f"FAIL {name}: {failure}")
			entries.append(test_json(idx, name, outcome.nanos, "failed", failure))
		}
	}

	for fault in test_faults(run_text) {
		failed += 1
		lines.append(f"FAIL {fault}")
	}

	summary_line := f"{selected.length()} tests, {failed} failed\n"
	shown := if lines.is_empty() { summary_line.clone() } else { f"{lines.join("\n")}\n{summary_line}" }
	return TestReport(
		text: f"{printed}{shown}",
		summary: shown,
		entries: entries,
		failed: failed,
		total: selected.length(),
		passed: passed,
		skipped: skipped,
	)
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
