// ms: allow_effect std.clock.read
// ms: allow_effect std.env.read
// ms: allow_effect std.process.run

import (
	working_directory from "@std/os/process.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	tool_ms from "../lib.ms",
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

test "a child that hangs keeps its output and gets a dump of its processes" {
	root := working_directory().get_or(".")
	ms := tool_ms(f"{root}/../..")
	stuck := watch(job(ms, ["run", f"{root}/watch_hang.ms"]), 8)?
	expect_equal(stuck.timed_out, true)?
	expect_equal(stuck.code, 137)?
	expect_equal(stuck.stdout.decode_utf8() or "", "started\n")?
	expect_true(stuck.dump.length() > 0)?
}
