// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	Promise, promise, wait_all from "@std/concurrency/promise.ms",
	read_file, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_ok from "@std/test/test.ms",
)

fn write_one(move path String, move data Bytes) fn() Void! {
	return () => write_file(path.clone(), data, replace: true).wait()
}

test "more large writes than pool slots all complete" {
	dir := expect_ok(temporary("manuscript-backpressure-"))?
	data := ("x".repeat(256 * 1024)).to_bytes()
	var writers List[Promise[Void]] = []
	for index in 0..24 {
		writers.append(promise(write_one(f"{dir.path()}/f{index}", data.clone())))
	}

	done := expect_ok(wait_all(writers))?
	expect_equal(done.length(), 24)?

	for index in 0..24 {
		back := expect_ok(read_file(f"{dir.path()}/f{index}").wait())?
		expect_equal(back.length(), 256 * 1024)?
	}
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
