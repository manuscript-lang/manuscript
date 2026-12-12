// The child of watch_test.ms: writes a line and then hangs, as a stuck fixture does.
import (
	stdout from "@std/io/io.ms",
	seconds, sleep from "@std/time.ms",
)

export fn main() Int {
	void stdout().write("started\n")
	void sleep(seconds(120)).wait()
	return 0
}
