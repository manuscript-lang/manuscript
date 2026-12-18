import (
	JsonValue, parse, stringify from "@std/data/json.ms",
	expect_equal from "@std/test/test.ms",

	inline_lines, render, render_phase, with_lines from "./expect.ms",
	Process, secondary_parse from "./observe.ms",
)

fn observed(text &String) JsonValue {
	return parse(text).get_or(JsonValue.Null)
}

test "a diagnostic renders as one line with its position" {
	report := observed(
		"{\"exit_code\":1,\"diagnostics\":[{\"code\":\"MS3000\",\"message\":\"a\\nb\",\"position\":{\"line\":9,\"column\":3}}]}"
	)
	expect_equal(render(report), ["expect-error: MS3000 9:3 a\\nb"])?
}

test "a clean check states its exit code" {
	report := observed("{\"exit_code\":0,\"diagnostics\":[]}")
	expect_equal(render(report), ["expect-exit: 0"])?
}

test "a span and a fix are kept" {
	report := observed(
		"{\"exit_code\":1,\"diagnostics\":[{\"code\":\"MS1000\",\"message\":\"m\",\"position\":{\"line\":3,\"column\":13},\"end\":{\"line\":3,\"column\":14},\"fix\":{\"position\":{\"line\":3,\"column\":13},\"end\":{\"line\":3,\"column\":14},\"replacement\":\":=\"}}]}"
	)
	expect_equal(
		render(report),
		["expect-error: MS1000 3:13-3:14 m", "expect-fix: 3:13-3:14 \":=\""]
	)?
}

test "lines written after a program are read back and replaced" {
	program := "// conform: phase=check\nexport fn main() Int { return 0 }\n"
	once := with_lines(program, ["expect-exit: 0"])
	expect_equal(inline_lines(once), ["expect-exit: 0"])?

	twice := with_lines(once, ["expect-error: MS1 1:1 x"])
	expect_equal(inline_lines(twice), ["expect-error: MS1 1:1 x"])?
	expect_equal(twice.starts_with(program), true)?
}

test "run lines carry exit, output and a partial marker" {
	report := observed("{\"exit_code\":3,\"stdout\":\"a\\n\\nb\",\"stderr\":\"\"}")
	expect_equal(
		render_phase("run", report),
		[
			"expect-exit: 3", "expect-stdout: a", "expect-stdout:", "expect-stdout: b",
			"expect-stdout-partial"
		],
	)?
}

test "test lines carry the summary counts" {
	report := observed(
		"{\"exit_code\":1,\"stderr\":\"\",\"report\":{\"summary\":{\"passed\":4,\"failed\":1}}}"
	)
	expect_equal(
		render_phase("test", report),
		["expect-exit: 1", "expect-tests: passed=4 failed=1"]
	)?
}

test "parse lines say whether fmt leaves the program alone" {
	report := observed("{\"diagnostics\":[],\"unchanged\":true}")
	expect_equal(render_phase("parse", report), ["expect-format: unchanged"])?
}

fn process(code Int, stdout, stderr &String) Process {
	return Process(
		code: code, stdout: stdout.clone(), stderr: stderr.clone(), timed_out: false,
		spawn_error: ""
	)
}

test "secondary parse distinguishes formatter failure from a rewrite" {
	before := "fn main() Void {}\n"
	after := "fn main() Void {\n}\n"
	failed_fields := (
		observed("{\"diagnostics\":[],\"fmt\":null,\"fmt_exit_code\":7}").as_map()
		or Map[String, JsonValue]()
	)
	rewritten_fields := (
		observed(
			"{\"diagnostics\":[],\"fmt\":\"fn main() Void {\\n}\\n\",\"unchanged\":false}"
		).as_map()
		or Map[String, JsonValue]()
	)
	failed := secondary_parse(
		failed_fields, before, before, process(0, "invalid JSON", "check error"),
		process(7, "partial output", "formatter error")
	)
	rewritten := secondary_parse(
		rewritten_fields, before, after, process(1, "{}", ""), process(0, "", "")
	)
	expect_equal((failed.get("clean") or JsonValue.Null).as_bool(), false)?
	expect_equal((rewritten.get("clean") or JsonValue.Null).as_bool(), false)?

	failed_detail := (failed.get("detail") or JsonValue.Null).as_string() or ""
	rewritten_detail := (rewritten.get("detail") or JsonValue.Null).as_string() or ""
	expect_equal(failed_detail.contains("formatter: exit=7"), true)?
	expect_equal(failed_detail.contains("invalid JSON"), true)?
	expect_equal(failed_detail.contains("check error"), true)?
	expect_equal(failed_detail.contains("partial output"), true)?
	expect_equal(failed_detail.contains("formatter error"), true)?
	expect_equal(rewritten_detail.contains("formatter: exit=0"), true)?
	expect_equal(rewritten_detail.contains("before ("), true)?
	expect_equal(rewritten_detail.contains("after ("), true)?
	expect_equal(failed_detail == rewritten_detail, false)?
}

test "secondary parse success retains its exact observation" {
	fields := (
		observed("{\"diagnostics\":[],\"fmt\":\"same\",\"unchanged\":true}").as_map()
		or Map[String, JsonValue]()
	)
	result := secondary_parse(
		fields, "same", "same", process(0, "{}", ""), process(0, "", "")
	)
	expect_equal(stringify(result).get(), "{\"clean\":true}")?
}

test "secondary parse failure details have a strict size cap" {
	long := "\\\"\n".repeat(4000)
	var checked = process(1, long, long)
	checked.timed_out = true
	checked.spawn_error = long.clone()

	var formatted = process(7, long, long)
	formatted.spawn_error = long.clone()

	fields := (
		observed("{\"diagnostics\":[],\"fmt\":null}").as_map()
		or Map[String, JsonValue]()
	)
	failed := secondary_parse(fields, long + "OLD", long + "NEW", checked, formatted)
	detail := (failed.get("detail") or JsonValue.Null).as_string() or ""
	expect_equal(detail.length() <= 2500, true)?
	expect_equal(detail.contains("formatter: exit=7"), true)?
	expect_equal(detail.contains("timed_out=true"), true)?
	expect_equal(detail.contains("before ("), true)?
	expect_equal(detail.contains("after ("), true)?
	expect_equal(detail.contains("OLD"), true)?
	expect_equal(detail.contains("NEW"), true)?
	expect_equal(detail.contains("formatter stdout:"), true)?
	expect_equal(detail.contains("formatter stderr:"), true)?
}
