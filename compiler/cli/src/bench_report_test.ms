import (
	parse from "@std/data/json.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	BenchOptions,
	BenchRun,
	bench_problem,
	compare_baseline,
	describe_limit,
	describe_stats,
	read_baseline from "./bench_report.ms",
)

fn options() BenchOptions {
	return BenchOptions(
		file: "bench.ms",
		build_type: "Release",
		json: false,
		list: false,
		ops: false,
		fail_fast: false,
		static: false,
		filter: "",
		timeout: "",
		exclude: "",
		repeat: "",
		match: "",
		time: "",
		samples: "",
		iterations: "",
		baseline: "",
		fail_over: "",
		bench: [],
		link: [],
		args: [],
	)
}

STATS String := "{\"iterations\":1000,\"operations\":1,\"samples\":10,\"min_ns\":1.5,\"median_ns\":2500,\"mean_ns\":2600.25,\"max_ns\":4000000,\"stddev_ns\":12,\"cpu_ns\":2700,\"allocations\":6,\"allocated_bytes\":2016,\"list_copies\":0,\"list_copy_bytes\":0,\"string_clones\":0,\"string_clone_bytes\":0,\"mir_ops\":21.1}"

test "a bench's statistics read as one line, each time in its own unit" {
	stats := parse(STATS).get()
	expect_equal(
		describe_stats(stats),
		"2.500 µs/op median (min 1.500 ns, mean 2.600 µs, max 4.000 ms, stddev 12.000 ns; 1000 iterations x 10 samples; cpu 2.700 µs/op; 21.10 MIR ops; 6 allocs, 2016 bytes, 0 list copies, 0 string clones per op)",
	)?
}

test "a limit reads as a duration" {
	expect_equal(describe_limit(100000000), "100ms")?
	expect_equal(describe_limit(600000000000), "600s")?
	expect_equal(describe_limit(1500000000), "1.5s")?
	expect_equal(describe_limit(1005000000), "1.005s")?
}

test "options that cannot work are refused with a reason" {
	expect_true(bench_problem(options()) == null)?

	var time = options()
	time.time = "0ms"
	expect_equal(
		bench_problem(time),
		"invalid --time \"0ms\"; use a duration of at least 1ms such as 200ms or 1s",
	)?

	var samples = options()
	samples.samples = "0"
	expect_equal(bench_problem(samples), "invalid --samples; use a positive integer")?

	var over = options()
	over.fail_over = "lots"
	expect_true(bench_problem(over) != null)?
}

test "a work count that rose past the bound regresses, a time never does" {
	earlier := read_baseline(
		"{\"benches\":[{\"name\":\"a\",\"stats\":{\"allocations\":100,\"median_ns\":1,\"mir_ops\":0}}]}",
		"old.json",
	).get()
	stats := parse(STATS).get()
	rows := [
		BenchRun(0, 0, "a", "passed", null, stats.clone()),
		BenchRun(1, 0, "b", "passed", null, stats.clone()),
		BenchRun(2, 0, "c", "failed", "boom", null),
	]
	tight := compare_baseline(rows, earlier, 3.0)
	expect_true(tight.regressed)?
	expect_equal(
		tight.lines,
		[
			"REGRESSED a: mir_ops 0 -> 21.10 (over the 3% bound)",
			"NEW b: not in the baseline"
		],
	)?

	// A count that was zero may rise by one; a loose bound lets the rest through.
	loose := compare_baseline(rows, earlier, 3000.0)
	expect_true(loose.regressed)?

	small := compare_baseline(
		[BenchRun(0, 0, "a", "passed", null, parse("{\"mir_ops\":1}").get())],
		earlier,
		3.0,
	)
	expect_true(not small.regressed)?
	expect_equal(small.lines.length(), 0)?
}

test "a baseline without benches is refused" {
	expect_true(read_baseline("[]", "old.json").is_error())?
	expect_true(read_baseline("{\"benches\":[]}", "old.json").is_ok())?
	expect_true(read_baseline("nonsense", "old.json").is_error())?
}
