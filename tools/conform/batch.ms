// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run

// Check fixtures share a standard library parse via --each in separate directories.
// Plain tests with a clean recording share a test runner. Any fixture whose batch
// observation differs from its recording runs again on its own.
import (
	JsonValue, parse, stringify from "@std/data/json.ms",
	access, canonicalize, copy, create_directory, temporary from "@std/os/fs.ms",
	CommandOutput, RunOptions, run from "@std/os/process.ms",
	seconds from "@std/time.ms",

	Fixture, materialize, parent_length, read_text, string_member from "./corpus.ms",
	render_phase from "./expect.ms",
	Process, check_result, invoke, normalized, number, read_report, same, shape,
	text_value, without_member from "./observe.ms",
)

// The most fixtures one `ms test` builds.
size UInt := 12
// Modules whose tests depend on the process, the clock or the network and so keep a
// process of their own.
solitary := ["@std/os/", "@std/net/", "@std/process", "@std/time", "@std/concurrency/"]

// Whether the expectation lines say: exit 0, every test passed, nothing on stderr.
fn plain_pass(lines &List[String]) Bool {
	if lines.length() != 2 or lines[0] != "expect-exit: 0" { return false }
	return (
		lines[1].starts_with("expect-tests: passed=")
		and lines[1].ends_with(" failed=0")
	)
}

// Whether `fx` is one source file run with no arguments, input or timeout.
fn plain_run(fx &Fixture) Bool {
	return (
		fx.phase == "test" and not fx.is_dir and fx.args.is_empty()
		and fx.stdin.length() == 0 and fx.timeout <= 0
	)
}

// Whether the recorded `report` has exit 0 and only the runner's own RUN and PASS lines
// on stdout.
fn quiet_report(fx &Fixture) Bool {
	report := fx.expected.get("report")
	if report == null or fx.expected.get("exit_code") == null { return false }
	if stringify(fx.expected.get("exit_code") or JsonValue.Null).get() != "0" {
		return false
	}

	for line in string_member(report, "stdout").split("\n") {
		quiet := (
			line == "" or line.starts_with("RUN ") or line.starts_with("PASS ")
			or line.ends_with(" tests, 0 failed")
		)
		if not quiet { return false }
	}

	return true
}

// Whether `fx` recorded a plain pass: one source file, no arguments or input, exit 0,
// quiet stderr and only the runner's own RUN and PASS lines on stdout.
fn batchable(fx &Fixture) Bool {
	if not plain_run(fx) { return false }
	if not fx.inline.is_empty() { return plain_pass(fx.inline) }
	if string_member(fx.expected, "stderr") != "" or not quiet_report(fx) {
		return false
	}

	source := read_text(fx.path)
	for module in solitary {
		if source.contains(module) { return false }
	}
	return true
}

// `test` with its `index` replaced.
fn reindexed(one &JsonValue, index UInt) JsonValue {
	match one {
		ObjectValue(fields) => {
			var out = Map[String, JsonValue]()

			for field in fields.entries() {
				if field.key == "index" {
					out.add("index", number(index.to_int() or 0))
				} else {
					out.add(field.key.clone(), field.value.clone())
				}
			}

			return JsonValue.ObjectValue(out)
		}
		_ => return one.clone()
	}
}

// The report `ms test` would have printed for `entry` alone, cut from a batch
// report, or null when it has no tests.
fn slice(report &JsonValue, entry &String) JsonValue? {
	prefix := f"{entry}::"
	mine := (report.get("tests") or JsonValue.Null).as_list() or []
	picked := mine.filter(one => string_member(one, "name").starts_with(prefix))
	if picked.is_empty() { return null }

	duration := picked.map(
		one => ((one.get("duration_ns") or JsonValue.Null).as_int() or 0)
	).sum()
	var fields = Map[String, JsonValue]()
	for field in (report.as_map() or Map[String, JsonValue]()).entries() {
		fields.add(field.key.clone(), field.value.clone())
	}
	fields.add(
		"tests",
		JsonValue.ArrayValue((0..picked.length()).map(at => reindexed(picked[at], at)))
	)

	var summary = Map[String, JsonValue]()
	total := picked.length().to_int() or 0
	summary.add("available", number(total))
	summary.add("selected", number(total))
	summary.add("passed", number(total))
	summary.add("failed", number(0))
	summary.add("skipped", number(0))
	summary.add("not_run", number(0))
	summary.add("duration_ns", number(duration))
	fields.add("summary", JsonValue.ObjectValue(summary))

	var kept = string_member(report, "stdout").split("\n").filter(
		line => line.starts_with(f"RUN {prefix}") or line.starts_with(
			f"PASS {prefix}"
		)
	)
	kept.append(f"{picked.length()} tests, 0 failed")
	fields.add("stdout", text_value(kept.join("\n") + "\n"))
	return JsonValue.ObjectValue(fields)
}

// The observation of one fixture, as `test_phase` forms it from its report.
fn observation(report &JsonValue) JsonValue {
	faultless := without_member(report, "fault")
	var keys = List[String]()
	shape(faultless, "", keys)
	keys.sort()

	var fields = Map[String, JsonValue]()
	fields.add("exit_code", number(0))
	fields.add("report", without_member(faultless, "duration_ns"))
	fields.add("shape", JsonValue.ArrayValue(keys.map(key => text_value(key))))
	fields.add("stderr", text_value(""))
	return JsonValue.ObjectValue(fields)
}

// Whether the observation of one fixture is its expectation.
fn matches(fx &Fixture, observed &JsonValue) Bool {
	if fx.inline.is_empty() { return same(fx.expected, observed) }
	return render_phase(fx.phase, observed) == fx.inline
}

// The ids of the fixtures of `group` whose observation inside one batch equals their
// recording.
fn matched(ms &String, group &List[Fixture], build_type &String) List[String] {
	scratch := temporary("ms-conform-").get()
	void create_directory(f"{scratch.path()}/w").get()

	// ms prints the resolved path (macOS temporary directories sit behind /var ->
	// /private/var), so <DIR> must name that.
	work := canonicalize(f"{scratch.path()}/w").get()
	var args = ["test"]

	for fx in group {
		materialize(fx, work)
		args.append(fx.entry.clone())
	}

	args.extend(["--json", "--build-type", build_type.clone()])

	out := invoke(ms, group[0], args, work, "".view_bytes())
	report := read_report(out, work)
	var ids = List[String]()
	if out.code != 0 or out.stderr != "" or report.get("unparsable_json") != null {
		return ids
	}

	for fx in group {
		cut := slice(report, fx.entry)
		if cut == null { continue }

		if matches(fx, observation(cut)) {
			ids.append(fx.id.clone())
		}
	}

	return ids
}

// Require the full report before comparing a row with its recording.
fn valid_report(report, text &JsonValue) Bool {
	return (
		(report.get("format") or JsonValue.Null).as_int() == 1
		and (report.get("diagnostics") or JsonValue.Null).as_list() != null
		and (text.get("stdout") or JsonValue.Null).as_string() != null
		and (text.get("stderr") or JsonValue.Null).as_string() != null
	)
}

// The outer command succeeds even when an individual check reports errors.
fn check_matches(fx &Fixture, row &JsonValue, work &String) Bool? {
	if (row.get("stderr") or JsonValue.Null).as_string() != "" { return null }

	code := (row.get("exit_code") or JsonValue.Null).as_int()
	if code == null or (code != 0 and code != 1) { return null }

	report := normalized(row.get("document") or JsonValue.Null, work)
	text := report.get("text")
	if text == null or not valid_report(report, text) { return null }

	completed := Process(
		code: code, stdout: "", stderr: "", timed_out: false, spawn_error: ""
	)
	observed := check_result(
		completed, report, code, string_member(text, "stdout"),
		string_member(text, "stderr")
	)
	return matches(fx, observed)
}

// Give each single-file check its own directory, with one shared standard library
// parse. A missing, malformed or differing observation is replayed individually.
fn check_group(ms &String, group &List[Fixture]) List[String]? {
	created := temporary("ms-conform-")
	if created.is_error() { return null }

	scratch := created.get()
	resolved := canonicalize(scratch.path())
	if resolved.is_error() { return null }

	root := resolved.get()
	var args = ["check", "--only", "types", "--json", "--with-text", "--each"]
	var paths = List[String](reserve: group.length())

	for i in 0..group.length() {
		work := f"{root}/w{i}"
		if create_directory(work).is_error() { return null }
		if copy(group[i].path, f"{work}/{group[i].entry}").is_error() { return null }

		paths.append(work.clone())
		args.append(f"{work}/{group[i].entry}")
	}

	// This deadline only bounds speculation. On any process error, leave every
	// fixture for the ordinary checker and its own unchanged watchdog.
	options := RunOptions(
		cwd: root.clone(), env: {"MS_UNDER_TEST": ms.clone()}, timeout: seconds(8)
	)
	return check_proofs(run(ms, args, options).wait(), group, paths)
}

// An interrupted command proves nothing, even if it had already written output.
export fn check_proofs(
	completed CommandOutput!, group &List[Fixture], paths &List[String]
) List[String]? {
	if out := completed {
		if out.exit_code != 0 or out.stderr.length() != 0 { return null }
		return matched_checks(group, out.stdout.decode_utf8() or "", paths)
	}

	return null
}

// Each reply must identify its input in the expected position.
fn matched_checks(
	group &List[Fixture], output &String, paths &List[String]
) List[String]? {
	var ids = List[String]()
	data := parse(output).get_or(JsonValue.Null)
	rows := (data.get("results") or JsonValue.Null).as_list() or []
	if rows.length() != group.length() or paths.length() != group.length() {
		return null
	}

	for i in 0..group.length() {
		row := rows[i]
		if string_member(row, "target") != f"{paths[i]}/{group[i].entry}" {
			return null
		}

		matches_row := check_matches(group[i], row, paths[i])
		if matches_row == null { return null }

		if matches_row == true { ids.append(group[i].id.clone()) }
	}

	return ids
}

// Leave projects, custom inputs and fixtures needing a surrounding tree alone.
fn plain_check(fx &Fixture) Bool {
	if fx.is_dir or fx.secondary or fx.timeout != 0 { return false }
	if not fx.args.is_empty() or fx.stdin.length() != 0 { return false }

	parent := parent_length(fx.path)
	if fx.entry != fx.path.slice(parent + 1, fx.path.length()) { return false }
	if access(f"{fx.path.slice(0, parent)}/support", 0).is_ok() { return false }

	source := read_text(fx.path)
	return not source.contains("../") and not source.contains("..\\")
}

// Amortize startup while bounding each process's accumulated analysis state.
check_size UInt := 24

fn checked(ms &String, chunk &List[Fixture]) List[String] {
	chosen := chunk.filter(fx => plain_check(fx))
	var ids = List[String]()
	var at UInt = 0

	while at + 1 < chosen.length() {
		end := (at + check_size).min(chosen.length())

		// Stop on the first unavailable batch so a stalled tool costs one extra
		// deadline per worker at most.
		result := check_group(ms, chosen.slice(at, end).get())
		if result == null { break }

		ids.extend(result)
		at = end
	}

	return ids
}

// The ids of the fixtures of `chunk` that a batch of their directory neighbors proved.
export fn proven(ms &String, chunk &List[Fixture], build_type &String) List[String] {
	if not chunk.is_empty() and chunk[0].phase == "check" { return checked(ms, chunk) }

	var directories = Map[String, List[Fixture]]()

	for fx in chunk {
		if not batchable(fx) { continue }

		key := fx.path.slice(0, parent_length(fx.path))
		var group = (directories.get(key) or List[Fixture]()).clone()
		group.append(fx.clone())
		directories.add(key.clone(), group)
	}

	var ids = List[String]()

	for entry in directories.entries() {
		var at UInt = 0

		while at < entry.value.length() {
			end := (at + size).min(entry.value.length())
			ids.extend(matched(ms, entry.value.slice(at, end).get(), build_type))
			at = end
		}
	}

	return ids
}
