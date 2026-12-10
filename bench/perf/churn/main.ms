// ms: allow_effect std.console.write
// ms: allow_effect std.fs.read
// ms: allow_effect std.clock.sleep

// Long-running fragmentation: the resident set after a program replaces blocks of
// random sizes for millions of operations, then frees most of them and keeps churning.
// A heap that reuses freed room (lowest address first) and gives idle pages back stays
// near the live bytes.
// `ms run bench/perf/churn/main.ms`. The report reads /proc/self/status (Linux only).
import (
	panic from "@std/core.ms",
	read_file from "@std/os/fs.ms",
	sleep from "@std/time.ms",
)

fn rss(label &String) Void {
	text := (
		read_file("/proc/self/status", null).wait().get().decode_utf8()
		or panic("called Optional.get() on null")
	)
	for line in text.lines() {
		if line.contains("VmRSS") {
			print(label + " " + line)
		}
	}
}

fn lcg(x UInt) UInt {
	return (x * 1103515245 + 12345) % 2147483648
}

fn block(x, max UInt) List[UInt] {
	var out List[UInt] = []
	n := 1 + x / 7 % max
	for i in 0..n { out.append(i) }
	return out
}

fn main() Void {
	slots_n UInt := 10000
	var slots List[List[UInt]] = []
	var x UInt = 12345

	for i in 0..slots_n {
		x = lcg(x)
		slots.append(block(x, 2000))
	}

	rss("filled      ")

	for i in 0..2000000 {
		x = lcg(x)

		at := (x / 3 % 10000)
		x = lcg(x)
		slots[at] = block(x, 500)
	}

	rss("churned     ")
	for i in 0..slots_n {
		if i % 20 != 0 { slots[i] = [] }
	}
	rss("freed 95%   ")
	void sleep(1500.milliseconds()).wait()  // the heap gives idle memory back after a decay (1 s)

	for i in 0..2000000 {
		x = lcg(x)

		at := (x / 3 % 10000)

		if at % 20 == 0 {
			x = lcg(x)
			slots[at] = block(x, 300)
		}
	}

	rss("churn again ")
}
