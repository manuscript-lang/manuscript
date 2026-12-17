// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run

import (
	JsonValue from "@std/data/json.ms",
	create_directory, temporary, write_file from "@std/os/fs.ms",
	RunOptions, run, working_directory from "@std/os/process.ms",
	expect_equal, expect_true from "@std/test/test.ms",
	milliseconds from "@std/time.ms",

	tool_ms from "../lib.ms",
	check_proofs, proven from "./batch.ms",
	Fixture, fixtures from "./corpus.ms",
	render from "./expect.ms",
	check_result, observe, process_result from "./observe.ms",
	Job, watch from "./watch.ms",
)

fn job(program &String, arguments &List[String]) Job {
	return Job(
		program: program.clone(), arguments: arguments.clone(),
		cwd: working_directory().get_or("."), env: Map[String, String](),
		input: "".to_bytes()
	)
}

test "a child that finishes reports its status and output" {
	root := working_directory().get_or(".")
	ms := tool_ms(f"{root}/../..")
	done := watch(job(ms, ["--version"]), 60)?
	expect_equal(done.code, 0)?
	expect_equal(done.timed_out, false)?
	expect_equal(done.dump, "")?
	expect_true(done.stdout.length() > 0)?
}

test "missing replay counts identify the build and child exit" {
	root := working_directory().get()
	ms := tool_ms(f"{root}/../..")
	scratch := temporary("ms-replay-test-")?
	dir := scratch.path() + "/tools"
	create_directory(dir)?
	write_file(f"{dir}/conform-run.ms", """
	// ms: allow_effect std.console.write
	// ms: allow_effect std.env.read
	import (
		env_vars from "@std/os/env.ms",
		args from "@std/os/process.ms",
	)
	fn main() Int {
		env := env_vars().get()
		if env.get("CONFORM_BUILD_TYPE") == "Release" { return 17 }
		print(f"{args()[1]}: 1/1")
		return 0
	}
	""").wait()?

	var env = Map[String, String]()
	env.add("MS", ms.clone())

	out := run(
		ms, ["run", f"{root}/../conform.ms", "--", "suite", "--enforce"],
		RunOptions(cwd: scratch.path().clone(), env: env)
	).wait()?
	expect_equal(out.exit_code, 1)?

	message := out.stderr.decode_utf8() or ""
	expect_true(message.contains("conform: no run counts (Release, child exit 17,"))?
	expect_true(message.contains("stdout 0 bytes, stderr 0 bytes"))?
}

test "a child that hangs keeps its output and gets a dump of its processes" {
	root := working_directory().get_or(".")
	ms := tool_ms(f"{root}/../..")
	stuck := watch(job(ms, ["run", f"{root}/watch_hang.ms"]), 8)?
	expect_equal(stuck.timed_out, true)?
	expect_equal(stuck.code, 137)?
	expect_equal(stuck.stdout.decode_utf8() or "", "started\n")?
	expect_true(stuck.dump.length() > 0)?

	// A stuck individual retry stays a failure in the recorded check result.
	out := process_result(stuck)
	report := check_result(out, JsonValue.Null, out.code, out.stdout, out.stderr)
	expect_equal(render(report), ["expect-exit: 137"])?
	expect_equal((report.get("timed_out") or JsonValue.Null).as_bool(), true)?
	expect_equal(out.stdout, "started\n")?
}

fn sample_checks(root &String) List[Fixture]! {
	dir := f"{root}/diagnostics"
	create_directory(dir)?
	write_file(
		f"{dir}/bad.ms",
		"// conform: phase=check\nfn f() Int => \"x\"\n"
		+ "// expect-error: MS3001 2:15 expected Int, found String (in the return value)\n",
	).wait()?
	write_file(
		f"{dir}/good.ms",
		"// conform: phase=check\nfn f() Int => 1\n// expect-exit: 0\n"
	).wait()?
	return ok(fixtures(root, "check", []))
}

test "one check batch proves a clean file and an expected type error" {
	ms := tool_ms(working_directory().get() + "/../..")
	scratch := temporary("ms-check-test-")?
	var group = sample_checks(scratch.path())?
	expect_equal(proven(ms, group, "Debug"), ["diagnostics/bad", "diagnostics/good"])?
	group[0].inline = ["expect-exit: 0"]
	expect_equal(proven(ms, group, "Debug"), ["diagnostics/good"])?
}

test "a stalled check batch leaves both checks for individual replay" {
	root := working_directory().get()
	ms := tool_ms(f"{root}/../..")
	scratch := temporary("ms-check-test-")?
	group := sample_checks(scratch.path())?
	expect_equal(group.length(), 2)?

	stalled := run(
		ms, ["run", f"{root}/watch_hang.ms"], RunOptions(timeout: milliseconds(250))
	).wait()
	expect_true(stalled.is_error())?
	expect_equal(stalled.err().kind, "ETIMEDOUT")?

	dir := scratch.path() + "/diagnostics"
	paths := [dir.clone(), dir.clone()]
	expect_true(check_proofs(stalled, group, paths) == null)?
	for fx in group {
		expect_equal(render(observe(ms, fx, "Debug")), fx.inline)?
	}
}
