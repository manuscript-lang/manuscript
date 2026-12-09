// conform: tags=closures,control-flow,faults,interpolation,lists,match,modules,mutation,records,stdlib-fs,stdlib-io,stdlib-json,stdlib-process,stdlib-testing,strings,testing,tier-io,try-result
// conform: phase=run
// conform: origin=scripts/conformance.ms
import (
	parse from "@std/data/json.ms",
	stdout from "@std/io/io.ms",
	arguments from "@std/os/env.ms",
	GlobOptions, glob from "@std/os/fs.ms",
	RunOptions, run from "@std/os/process.ms",
	expect_equal,
	expect_false,
	expect_true,
	expect_value,
	fail from "@std/test/test.ms",
)

// Run from the repository root: ms run scripts/conformance.ms -- /absolute/path/to/ms
// all 0 1. Each source file keeps its own compiler graph, process, host roots and test
// report.
type Summary {
	available, selected, passed, failed, skipped, not_run Int
}

type Case {
	name, status String
}

type FixtureError {
	file, phase, failure String
}

type Report {
	format Int
	completed Bool
	exit_code Int
	tests List[Case]
	summary Summary
	fixture_errors List[FixtureError] = []
}

fn validate(report Report) Result[Void, Error] {
	expect_equal(report.format, expected: 1)?
	expect_true(report.completed)?
	expect_equal(report.exit_code, expected: 0)?
	expect_true(report.fixture_errors.is_empty())?
	expect_true(report.summary.available > 0)?
	expect_equal(report.summary.selected, expected: report.summary.available)?
	expect_equal(report.summary.failed, expected: 0)?
	expect_equal(report.summary.not_run, expected: 0)?
	expect_equal(
		report.tests.length(), expected: (report.summary.selected.to_uint64() or 0)
	)?
	(
		expect_equal(
			report.summary.passed + report.summary.skipped,
			expected: (report.summary.selected)
		)?
	)

	var passed = 0
	var skipped = 0

	for entry in report.tests {
		if entry.status == "passed" {
			passed += 1
		} else if entry.status == "skipped" {
			skipped += 1
		} else {
			return fail(f"{entry.name}: incomplete or failed test ({entry.status})")
		}
	}

	expect_equal(passed, expected: report.summary.passed)?
	expect_equal(skipped, expected: report.summary.skipped)?
}

fn inventory(suite String) Result[List[String], Error] {
	var files List[String] = []

	if suite == "all" or suite == "core" {
		core := glob("tests/e2e/testdata/accept", GlobOptions(patterns: ["*.ms"]))?
		expect_false(core.is_empty())?
		for file in core {
			files.append(f"tests/e2e/testdata/accept/{file.path}")
		}

		projects := glob(
			"tests/e2e/testdata/projects",
			GlobOptions(patterns: ["*/conformance_test.ms"])
		)?
		expect_false(projects.is_empty())?
		for file in projects {
			files.append(f"tests/e2e/testdata/projects/{file.path}")
		}
		for file in [
			"examples/hello/test.ms", "examples/tooling-demo/src/math.ms",
			"pkg/tooling/format/testdata/compact.input.ms",
			"pkg/tooling/format/testdata/compact.golden.ms"
		] {
			files.append(file)
		}
	}

	if suite == "all" or suite == "stdlib" {
		library := glob("tests/e2e/testdata/stdlib", GlobOptions(patterns: ["*.ms"]))?
		expect_false(library.is_empty())?
		for file in library {
			files.append(f"tests/e2e/testdata/stdlib/{file.path}")
		}
	}

	expect_false(files.is_empty())?
	return ok(files.sorted((left, right) => left.compare(right)))
}

fn selected(index, shard, count Int) Bool {
	return index % count == shard
}

fn run_conformance(args List[String]) Result[Void, Error] {
	if args.length() != 4 {
		return fail(
			"usage: conformance <ms executable> <all|core|stdlib> <shard> <count>"
		)
	}

	ms := args[0]
	suite := args[1]
	expect_true(suite == "all" or suite == "core" or suite == "stdlib")?

	shard := (expect_value(args[2].parse_int())?)
	count := (expect_value(args[3].parse_int())?)
	expect_true(count > 0 and shard >= 0 and shard < count)?

	files := inventory(suite)?
	var index = 0
	var failed = 0
	var ran = 0

	for file in files {
		if selected(index, shard, count) {
			ran += 1
			emit(f"TEST {file}")?

			result := run_file(ms, file.clone())

			match result {
				ok(_) => emit(f"PASS {file}")?
				error(cause) => {
					emit(f"FAIL {file}: {cause.message}")?
					failed += 1
				}
			}
		}

		index += 1
	}

	emit(f"{ran} files, {failed} failed")?
	expect_equal(failed, expected: 0)?
}

fn run_file(ms, file String) Result[Void, Error] {
	output := run(
		ms, ["test", file.clone(), "--json", "--timeout=30s"],
		RunOptions(timeout: 3.minutes(), max_output_bytes: 16000000)
	).wait()?
	text := expect_value(output.stdout.decode_utf8())?
	stderr := expect_value(output.stderr.decode_utf8())?

	match check_output(output.exit_code, text) {
		ok(_) => return ok()
		error(cause) => {
			emit(f"{text}\n{stderr}")?
			return error(cause)
		}
	}
}

fn check_output(status Int, text String) Result[Void, Error] {
	expect_equal(status, expected: 0)?

	report := parse[Report](text)?
	return validate(report)
}

export fn main() Int {
	match run_conformance(arguments()) {
		ok(_) => return 0
		error(cause) => {
			_written := stdout().write(f"{cause.message}\n")
			return 1
		}
	}
}

test "reports require complete nonempty executions and count explicit skips" {
	var report = Report(
		1, true, 0, [Case("pass", "passed"), Case("skip", "skipped")],
		Summary(2, 2, 1, 0, 1, 0)
	)
	validate(report)?
	report.completed = false
	expect_true(validate(report).is_error())?
	report.completed = true
	report.summary.not_run = 1
	expect_true(validate(report).is_error())?
	report.summary.not_run = 0
	report.tests = [Case("pass", "failed"), Case("skip", "skipped")]
	expect_true(validate(report).is_error())?
	(
		expect_true(
			validate(
				Report(1, true, 0, [], Summary(0, 0, 0, 0, 0, 0))
			).is_error()
		)?
	)
	expect_true(check_output(1, "{}").is_error())?
	expect_true(check_output(0, "not JSON").is_error())?
}

test "shards cover every inventory entry exactly once" {
	for count in [1, 3, 4] {
		var index = 0

		while index < 179 {
			var hits = 0
			var shard = 0

			while shard < count {
				if selected(index, shard, count) { hits += 1 }
				shard += 1
			}

			expect_equal(hits, expected: 1)?
			index += 1
		}
	}
}

fn emit(text String) Result[Void, Error] {
	stdout().write(f"{text}\n")?
}

test "invalid suite and shard arguments fail before running children" {
	expect_true(run_conformance([]).is_error())?
	expect_true(run_conformance(["ms", "unknown", "0", "1"]).is_error())?
	expect_true(run_conformance(["ms", "core", "0", "0"]).is_error())?
	expect_true(run_conformance(["ms", "core", "-1", "3"]).is_error())?
	expect_true(run_conformance(["ms", "core", "3", "3"]).is_error())?
	expect_true(run_conformance(["ms", "core", "no", "3"]).is_error())?
}

test "child launch failures are returned to the fixture dispatcher" {
	expect_true(run_file(".", "fixture.ms").is_error())?
}

test "fixture lifecycle errors invalidate an otherwise successful report" {
	var report = Report(1, true, 0, [Case("pass", "passed")], Summary(1, 1, 1, 0, 0, 0))
	report.fixture_errors.append(
		FixtureError("fixture.ms", "after_all", "cleanup failed")
	)
	expect_true(validate(report).is_error())?
}
// expect-exit: 1
// expect-stdout: usage: conformance <ms executable> <all|core|stdlib> <shard> <count>
