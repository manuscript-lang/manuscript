// conform: tags=testing,tier-io
// conform: phase=test
// ms: allow_effect std.process.run
import (
	promise from "@std/concurrency/promise.ms",
	OpenMode, open, read_file, temporary, write_file from "@std/os/fs.ms",
	posix, windows from "@std/os/path.ms",
	RunOptions, run, which from "@std/os/process.ms",
	Os, os from "@std/os/system.ms",
	expect_equal, expect_ok, expect_true from "@std/test/test.ms",
)

test "Path.to_namespaced_path preserves POSIX path flavor" {
	p := posix("/tmp/sample.txt").to_namespaced_path()
	expect_equal(p.text, "/tmp/sample.txt")?
	expect_equal(p.separator(), "/")?
	expect_equal(p.delimiter(), ":")?

	rel_posix := posix("a/b").to_namespaced_path()
	expect_equal(rel_posix.separator(), "/")?

	rel_win := windows("a\\b").to_namespaced_path()
	expect_equal(rel_win.separator(), "\\")?

	abs_win := windows("C:\\tmp\\sample.txt").to_namespaced_path()
	expect_equal(abs_win.text, "\\\\?\\C:\\tmp\\sample.txt")?
	expect_equal(abs_win.separator(), "\\")?
}

test "process.run accepts max_output_bytes above INT64_MAX without overflow" {
	prog := if os() == Os.Windows { "cmd" } else { "sh" }
	argv := if os() == Os.Windows { ["/c", "echo ok"] } else { ["-c", "echo ok"] }
	out := expect_ok(
		run(
			prog, argv,
			RunOptions(max_output_bytes: 18446744073709551615, timeout: 10.seconds())
		).wait()
	)?
	expect_equal(out.exit_code, 0)?
	expect_true((out.stdout.decode_utf8() or "").contains("ok"))?
}

test "cancelling concurrent blocking-pool fs.open jobs neither leaks FDs nor crashes" {
	dir := expect_ok(temporary("manuscript-pool-cancel-"))?
	path := f"{dir.path()}/probe.txt"
	expect_ok(write_file(path, "payload", replace: true).wait())?

	for round in 0..40 {
		void round

		target := path.clone()

		job := promise(
			fn() Bool! {
				var f = open(target, OpenMode.Read)?
				void f.close()
				return ok(true)
			}
		)

		job.cancel()
		void job.wait()
	}

	back := expect_ok(read_file(path).wait())?
	expect_equal(back.decode_utf8() or "", "payload")?
}

test "write_file writes across a FIFO even before a reader opens and past pipe buffer size" {
	if os() == Os.Windows { return }
	mkfifo := which("mkfifo")
	if mkfifo == null { return }

	dir := expect_ok(temporary("manuscript-fifo-write-"))?
	fifo := f"{dir.path()}/pipe"
	made := expect_ok(run(mkfifo, [fifo.clone()]).wait())?
	expect_equal(made.exit_code, 0)?

	payload := "f".repeat(256 * 1024)
	writer := write_file(fifo.clone(), payload, replace: true)
	reader := read_file(fifo.clone())
	expect_ok(writer.wait())?

	got := expect_ok(reader.wait())?
	expect_equal(got.length(), 256 * 1024)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
