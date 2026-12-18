// conform: tags=stdlib-process,testing,tier-io
// conform: phase=test
// conform: origin=issue 2165
import (
	CommandOutput, RunOptions, SpawnOptions, run, spawn from "@std/os/process.ms",
	Os, os from "@std/os/system.ms",
	expect_contains, expect_equal, expect_true from "@std/test/test.ms",
	seconds from "@std/time.ms",
)

fn print_cwd() List[String] {
	if os() == Os.Windows { return ["/c", "cd"] }
	return ["-c", "pwd -P"]
}

fn print_probe() List[String] {
	if os() == Os.Windows { return ["/c", "echo %MS_PROBE%"] }
	return ["-c", "echo $MS_PROBE"]
}

fn shell() String {
	if os() == Os.Windows { return "cmd" }
	return "sh"
}

fn root() String {
	if os() == Os.Windows { return "C:\\Windows" }
	return "/"
}

test "run starts the child in cwd with extra environment" {
	output := run(shell(), print_cwd(), RunOptions(cwd: root())).wait()?
	expect_equal(output.exit_code, 0)?
	expect_contains(output.stdout.decode_utf8() or "", root())?

	probed := run(shell(), print_probe(), RunOptions(env: {"MS_PROBE": "from-env"})).wait()?
	expect_contains(probed.stdout.decode_utf8() or "", "from-env")?
}

test "run reports the child's peak resident set" {
	output := run(shell(), print_cwd()).wait()?
	expect_true(output.max_resident_bytes > 0)?
}

test "spawn accepts cwd and env and reports the peak resident set after wait" {
	child := spawn(
		shell(),
		print_probe(),
		SpawnOptions(env: {"MS_PROBE": "spawned"}, cwd: root()),
	)?
	expect_equal(child.wait(seconds(-1)).err().kind, "EINVAL")?
	expect_equal(child.max_resident_bytes(), 0)?
	expect_equal((child.wait()?), 0)?
	peak := child.max_resident_bytes()
	expect_true(peak > 0)?
	expect_equal(child.wait()?, 0)?
	expect_equal(child.max_resident_bytes(), peak)?
}

test "bad cwd and variable names are rejected" {
	invalid CommandOutput! := error(Error("invalid input", kind: "EINVAL"))
	expect_equal(
		run(shell(), print_cwd(), RunOptions(env: {"A=B": "x"})).wait(),
		invalid,
	)?

	missing := run(shell(), print_cwd(), RunOptions(cwd: "/definitely/not/here")).wait().err()
	expect_equal(missing.kind, "ENOENT")?
	expect_equal(missing.message, "not found: working directory /definitely/not/here")?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
