// ms: allow_effect std.fs.read

// What `ms bench` prints and writes: the options it checks, the one line a bench's
// statistics make, the work counts a baseline compares, and the `--json` document.
// Parity with src/cli/bench_command.c.
import (
	Bytes from "@std/bytes.ms",
	JsonValue, parse from "@std/data/json.ms",
	floor from "@std/math/math.ms",
	compile from "@std/regex.ms",
	parse_duration from "@std/time.ms",

	BenchDocument, BenchEntry, JsonDiag, TestSummary from "./report_json.ms",
	JsonPos from "@tooling/json_document.ms",
	json_pretty_ordered from "@tooling/json_out.ms",
)

export type BenchOptions {
	file, build_type String
	json, list, ops, fail_fast, static Bool
	filter, timeout, exclude, repeat String
	match String
	time, samples, iterations, baseline, fail_over String
	bench, link, args List[String]
}

// The default limit on one bench: ten minutes.
export DEFAULT_TIMEOUT_NS Int := 600000000000
NANOS_PER_MS Int := 1000000
// The counters a baseline compares: work done, not time, so a loaded machine does not
// flake.
WORK_COUNTERS List[String] := [
	"mir_ops", "allocations", "allocated_bytes", "list_copies", "list_copy_bytes",
	"string_clones", "string_clone_bytes"
]

// The first option of `options` whose value is unusable, as the message `ms bench`
// refuses it with.
export fn bench_problem(options &BenchOptions) String? {
	if not options.timeout.is_empty() and parse_duration(options.timeout).is_error() {
		return f"invalid --timeout \"{options.timeout}\"; use a duration such as 30s or 2m, or 0 to disable"
	}

	if not options.time.is_empty() {
		span := parse_duration(options.time)
		if span.is_error() or span.get().nanos < NANOS_PER_MS {
			return f"invalid --time \"{options.time}\"; use a duration of at least 1ms such as 200ms or 1s"
		}
	}

	bad := (
		positive_problem("--repeat", options.repeat)
		or positive_problem("--samples", options.samples)
		or positive_problem("--iterations", options.iterations)
	)
	if bad != null { return bad }
	if not options.fail_over.is_empty() and fail_over_of(options) == null {
		return f"invalid --fail-over \"{options.fail_over}\"; use a percentage such as 3"
	}

	return (
		selection_problem("--match", options.match)
		or selection_problem("--exclude", options.exclude)
	)
}

fn positive_problem(flag, value &String) String? {
	if value.is_empty() or (value.parse_int() or 0) >= 1 { return null }
	return f"invalid {flag}; use a positive integer"
}

fn selection_problem(flag, pattern &String) String? {
	if pattern.is_empty() { return null }

	compiled := compile(pattern)
	if compiled.is_ok() { return null }

	return f"invalid {flag}: {compiled.err().message}; supply a valid regular expression"
}

// The rise over a baseline a work count may have, in percent (default 3).
export fn fail_over_of(options &BenchOptions) Float? {
	if options.fail_over.is_empty() { return 3.0 }

	text := options.fail_over.cut_suffix("%") or options.fail_over.clone()
	return text.parse_float()
}

// A duration in nanoseconds with a fitting unit: `12.300 ns`, `4.560 µs`, `7.890 ms`,
// `1.230 s`.
fn format_ns(nanos Float) String {
	if nanos.is_nan() { return "NaN s" }
	if nanos < 1000.0 { return f"{nanos.to_fixed(3)} ns" }
	if nanos < 1000000.0 { return f"{(nanos / 1000.0).to_fixed(3)} µs" }
	if nanos < 1000000000.0 { return f"{(nanos / 1000000.0).to_fixed(3)} ms" }

	return f"{(nanos / 1000000000.0).to_fixed(3)} s"
}

// A per-operation count: whole numbers print as integers, fractions with two decimals.
fn count_text(value Float) String {
	if value == floor(value) { return value.to_fixed(0) }
	return value.to_fixed(2)
}

fn number_of(object &JsonValue, key &String) Float {
	found := object.get(key)
	if found == null { return nan() }

	return number_text(found).parse_float() or nan()
}

// The text of a number, or one that does not parse.
fn number_text(value &JsonValue) String {
	match value {
		NumberValue(text) => return text.clone()
		_ => return "NaN"
	}
}

fn has_member(object &JsonValue, key &String) Bool => object.get(key) != null

fn nan() Float => 0.0 / 0.0

// The one-line summary of a bench's statistics.
export fn describe_stats(stats &JsonValue) String {
	var text = f"{format_ns(number_of(stats, "median_ns"))}/op median (min {format_ns(number_of(stats, "min_ns"))}, mean {format_ns(number_of(stats, "mean_ns"))}, max {format_ns(number_of(stats, "max_ns"))}, stddev {format_ns(number_of(stats, "stddev_ns"))}; "
	text = f"{text}{number_of(stats, "iterations").to_fixed(0)} iterations x {number_of(stats, "samples").to_fixed(0)} samples; cpu {format_ns(number_of(stats, "cpu_ns"))}/op"

	ops := number_of(stats, "mir_ops")
	if ops > 0.0 { text = f"{text}; {count_text(ops)} MIR ops" }
	if has_member(stats, "allocations") {
		text = f"{text}; {count_text(number_of(stats, "allocations"))} allocs, {count_text(number_of(stats, "allocated_bytes"))} bytes, {count_text(number_of(stats, "list_copies"))} list copies, {count_text(number_of(stats, "string_clones"))} string clones per op"
	}
	return f"{text})"
}

// The statistics of the last `MSBENCH` line the bench's records hold, or null. The
// records hold raw output bytes, so each line is read on its own.
export fn measurement(raw &Bytes) JsonValue? {
	var found String? = null
	n := raw.length()
	var pos = 0

	while pos < n.to_int_wrapping() {
		var end = pos
		while end < n.to_int_wrapping() and raw[end] != 10 { end += 1 }

		chunk := raw.slice(pos.to_uint64_wrapping(), end.to_uint64_wrapping())
		line := if chunk.is_ok() { chunk.get().decode_utf8() or "" } else { "" }
		pos = if end < n.to_int_wrapping() { end + 1 } else { n.to_int_wrapping() }
		if line.starts_with("MSBENCH ") {
			found = line.slice(8, line.length())
		}
	}

	text := found
	if text == null { return null }

	parsed := parse(text)
	if parsed.is_error() { return null }

	return parsed.get()
}

// A limit as a `Duration` reads: `600s`, `100ms`, `1.5s`.
export fn describe_limit(nanos Int) String {
	ms := nanos / NANOS_PER_MS
	if ms < 1000 { return f"{ms}ms" }

	var fraction = f"{1000 + ms % 1000}".slice(1, 4)
	while fraction.ends_with("0") {
		fraction = fraction.slice(0, fraction.length() - 1)
	}
	return if fraction.is_empty() { f"{ms / 1000}s" } else { f"{ms / 1000}.{fraction}s" }
}

// What one bench's process did.
export type BenchOutcome {
	measured Bool
	message String
	stats JsonValue?
}

// One planned bench's row of the report.
export type BenchRun {
	index, nanos Int
	name, status String
	failure String?
	stats JsonValue?
}

// The members of the document, in the order `ms bench --json` of C writes them.
fn document_order() List[String] {
	return [
		"listed", "repeat", "shuffle_seed", "format", "source_root", "benches",
		"summary", "completed", "exit_code", "reason", "stdout", "diagnostics"
	]
}

export type BenchReport {
	rows List[BenchRun]
	available, repeat, exit_code, nanos Int
	source_root, reason, output String
	listed, completed Bool
	problems List[JsonDiag] = []
}

// The JSON result of a run (format 1).
fn BenchReport.json() String {
	var passed = 0
	var failed = 0

	for row in self.rows {
		if row.status == "passed" { passed += 1 }
		if row.status == "failed" { failed += 1 }
	}

	not_run := if self.completed {
		self.rows.length().to_int_wrapping() - passed - failed
	} else {
		0
	}
	entries := self.rows.map(
		row => BenchEntry(
			row.index, row.nanos, row.name.clone(), row.status.clone(),
			row.failure.clone(), row.stats.clone()
		)
	)
	return json_pretty_ordered(
		BenchDocument(
			1,
			self.source_root.clone(),
			entries,
			TestSummary(
				self.available, self.rows.length().to_int_wrapping(), passed, failed, 0,
				not_run, self.nanos
			),
			self.completed,
			self.exit_code,
			self.output.clone(),
			self.problems.clone(),
			if self.reason.is_empty() { null } else { self.reason.clone() },
			if self.listed { true } else { null },
			if self.repeat > 0 { self.repeat } else { null },
		),
		document_order(),
	).get()
}

// The `benches` array of the `--baseline` result in `text`, by name, or the reason it
// cannot be used.
export fn read_baseline(text, path &String) Map[String, JsonValue]! {
	parsed := parse(text)
	if parsed.is_error() {
		return error(
			Error(
				f"--baseline {path} is not the JSON that `ms bench --json` writes"
			)
		)
	}

	var out = Map[String, JsonValue]()
	document := parsed.get()
	benches := document.get("benches")
	if benches == null {
		return error(
			Error(
				f"--baseline {path} has no benches; save `ms bench --json` output"
			)
		)
	}
	if not is_array(benches) {
		return error(
			Error(
				f"--baseline {path} has no benches; save `ms bench --json` output"
			)
		)
	}

	add_rows(benches, out)
	return ok(out)
}

fn is_array(value &JsonValue) Bool {
	match value {
		ArrayValue(_) => return true
		_ => return false
	}
}

fn add_rows(benches &JsonValue, var out &Map[String, JsonValue]) Void {
	match benches {
		ArrayValue(items) => {
			for item in items { add_row(item, out) }
		}
		_ => return
	}
}

fn add_row(row &JsonValue, var out &Map[String, JsonValue]) Void {
	name := row.get("name")
	stats := row.get("stats")
	if name == null or stats == null { return }

	label := text_of(name)
	if label != null { out[label.clone()] = stats.clone() }
}

// The text of a string value, or null for another kind.
fn text_of(value &JsonValue) String? {
	match value {
		StringValue(text) => return text.clone()
		_ => return null
	}
}

// The lines a baseline comparison prints, and whether any work count regressed.
export type BaselineCheck {
	lines List[String]
	regressed Bool
}

// The lines that compare the work counts of each measured bench with the baseline:
// `NEW` for a bench it lacks and `REGRESSED` for a count that rose by more than `bound`
// percent.
export fn compare_baseline(
	rows &List[BenchRun], earlier &Map[String, JsonValue], bound Float
) BaselineCheck {
	var lines = List[String]()
	var regressed = false

	for row in rows {
		now := row.stats
		if now == null { continue }

		before := earlier.get(row.name)

		if before == null {
			lines.append(f"NEW {row.name}: not in the baseline")
			continue
		}

		for counter in WORK_COUNTERS {
			was := number_of(before, counter)
			is := number_of(now, counter)
			if was.is_nan() or is.is_nan() { continue }

			// A counter that was zero may rise by up to one before it counts.
			allowed := was * (1.0 + bound / 100.0) + if was == 0.0 { 1.0 } else { 0.0 }

			if is > allowed {
				regressed = true

				shown := if bound == floor(bound) {
					bound.to_fixed(0)
				} else {
					bound.to_string()
				}
				lines.append(
					f"REGRESSED {row.name}: {counter} {count_text(was)} -> {count_text(is)} (over the {shown}% bound)"
				)
			}
		}
	}

	return BaselineCheck(lines, regressed)
}

export fn unknown_bench_problem(message, phase, file &String) JsonDiag {
	at := if file.is_empty() {
		JsonPos("", 0, 0, 0)
	} else {
		JsonPos(file.clone(), 1, 1, 0)
	}
	return JsonDiag("MST001", phase.clone(), message.clone(), at)
}
