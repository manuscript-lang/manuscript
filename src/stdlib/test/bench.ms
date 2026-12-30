// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read

import (
	stdout from "@std/io/io.ms",
	max, min, sqrt from "@std/math/math.ms",
	env from "@std/os/env.ms",
	ResourceUsage, resource_usage from "@std/os/process.ms",
	RuntimeCounts, runtime_counts from "@std/os/system.ms",
	fail from "@std/test/test.ms",
	monotonic from "@std/time.ms",

	msstd_bench_sink, msstd_core_profile_begin, msstd_core_profile_end,
	msstd_core_profile_json from "@std/internal/abi/process.ms",
	signed from "@std/internal/runtime/errors.ms",
)

/*
Measurement driver for `bench` blocks. `ms bench` runs each block in its own process. The block's body is one
iteration; this module repeats it, times it and reports per-iteration statistics. The entry that `ms bench` builds
calls `run_bench_block` with the block's body, so programs do not call it themselves.
The whole body is timed, and its last value, when it has one, is kept so the work that computed it stays in the program.

Settings come from environment variables that `ms bench` fills from its flags: `MS_BENCH_TIME_MS` (target time per
sample, default 100), `MS_BENCH_SAMPLES` (default 10) and `MS_BENCH_ITERATIONS` (a fixed iteration count; 0
calibrates). A block written `bench "name" per N:` performs N operations per iteration, and every statistic is per
operation.

The result is one line on standard output: `MSBENCH ` followed by a JSON object. It holds the time in nanoseconds per operation
(one operation per iteration by default) and the process CPU time per operation (`cpu_ns`, user plus kernel,
which ignores time spent waiting for a CPU). It also holds the runtime's work counters per operation (allocations,
bytes allocated), taken from one extra counted run.
*/
type Settings {
	// Target duration of one sample in nanoseconds; calibration grows the iteration
	// count until a sample takes this long.
	target_nanoseconds Int
	// Timed samples to take.
	samples UInt
	// Fixed iterations per sample; 0 calibrates from the target duration.
	iterations Int
	// Record per-function profile counters during the counted run.
	profile Bool
}

// Calibration never runs more iterations than this per sample.
max_iterations := 100000000

// Keeps `value` in the program, so the work that computed it is not optimized away.
// `ms bench` calls it with the last value of a bench body; a bench may call it on a
// value it computes before the end.
export fn keep[T](value &T) Void {
	msstd_bench_sink(value)
}

// The iterations per sample: the configured count, or the count that fills the target
// time. Calibrating doubles as the warmup.
fn calibrate[F](body fn(var &F) Void!, var state &F, config &Settings) Int! {
	var count = max(config.iterations, 1)
	if config.iterations != 0 { return ok(count) }

	while true {
		elapsed := time_batch(body, state, count)?
		if elapsed >= config.target_nanoseconds or count >= max_iterations { break }

		count = next_count(count, elapsed, config.target_nanoseconds)
	}

	return ok(count)
}

// The per-operation CPU time, in nanoseconds, between two usage readings.
fn cpu_per_operation(before, after &ResourceUsage, runs Int) Float {
	micros := (
		after.user_microseconds + after.system_microseconds - before.user_microseconds
		- before.system_microseconds
	)
	return micros.to_float() * 1000.0 / runs.to_float()
}

// The JSON fields for the runtime work counters, per operation, between two readings.
fn counter_fields(before, after &RuntimeCounts, operations Int) String {
	ops := operations.to_float()
	allocations := (after.allocations - before.allocations).to_float() / ops
	allocated := (after.allocated_bytes - before.allocated_bytes).to_float() / ops
	mir_ops := (after.operations - before.operations).to_float() / ops
	return f"\"allocations\":{allocations},\"allocated_bytes\":{allocated},\"mir_ops\":{mir_ops}"
}

// The JSON fields for the spread of the per-operation times.
fn stat_fields(times &List[Float]) String {
	sorted := times.sorted(
		(a, b) => (if a < b { -1 } else { (if a > b { 1 } else { 0 }) })
	)
	n := sorted.length().to_float()
	mean := sorted.fold(0.0, (total, t) => total + t) / n
	deviations := sorted.map(t => (t - mean) * (t - mean))
	variance := deviations.fold(0.0, (total, d) => total + d) / n
	last := sorted.length() - 1
	median := (sorted[last / 2] + sorted[(last + 1) / 2]) / 2.0
	return f"\"min_ns\":{sorted[0]},\"median_ns\":{median},\"mean_ns\":{mean},\"max_ns\":{sorted[last]},\"stddev_ns\":{sqrt(variance)}"
}

// Runs one counted iteration and formats the work counters (and optional profile
// array).
fn run_counted[F](
	body fn(var &F) Void!,
	var state &F,
	profile Bool,
	operations Int
) String! {
	before := runtime_counts()?
	if profile { msstd_core_profile_begin() }

	run_result := body(state)
	if profile { msstd_core_profile_end() }
	if run_result.is_error() { return error(run_result.err()) }

	counters := counter_fields(before, runtime_counts()?, operations)
	if not profile { return ok(counters) }

	return ok(f"{counters},\"profile\":{msstd_core_profile_json(operations)}")
}

/*
Runs `work` repeatedly and writes the statistics line, per operation, where each run performs `operations` operations (at least 1).
*/
fn measure[F](operations Int, work fn(var &F) Void!, var state &F) Void! {
	if operations < 1 { return fail("measure: operations must be at least 1") }

	body := work
	config := settings()
	count := calibrate(body, state, config)?
	var times = List[Float](reserve: config.samples)
	cpu_before := resource_usage()?

	for unused in 0..config.samples {
		elapsed := time_batch(body, state, count)?
		times.append(elapsed.to_float() / (count * operations).to_float())
	}

	cpu_ns := cpu_per_operation(
		cpu_before, resource_usage()?, count * signed(config.samples) * operations
	)
	stats := stat_fields(times)

	// One more run, counted: the runtime's work counters do not depend on machine load,
	// so the per-operation figures are exact and a change in them is a change in the
	// work done.
	counters := run_counted(body, state, config.profile, operations)?
	line := f"MSBENCH \{\"iterations\":{count},\"operations\":{operations},\"samples\":{config.samples},{stats},\"cpu_ns\":{cpu_ns},{counters}\}\n"
	void stdout().write(line).get()
}

// Called by the entry that `ms bench` builds, with each block's body; programs do not
// call it. The body is one iteration to repeat and time.
// ms: effect std.clock.read
// ms: effect std.console.write
// ms: effect std.env.read
// ms: effect std.process.read
// ms: effect std.system.read
export fn run_bench_block(body fn() Void!, operations Int) Void! {
	var unused = 0
	return measure(operations, (var state) => body(), unused)
}

// Called by the entry that `ms bench` builds for a file with a `make_fixture`, with
// each block's body, which takes the file's fixture; programs do not call it. The
// fixture is made, and `before_all` and `before_each` have run, before the timing
// starts, and `after_each` and `after_all` run after it.
// ms: effect std.clock.read
// ms: effect std.console.write
// ms: effect std.env.read
// ms: effect std.process.read
// ms: effect std.system.read
export fn run_bench_fixture[F](
	body fn(var &F) Void!,
	operations Int,
	var state &F
) Void! {
	return measure(operations, body, state)
}

fn settings() Settings {
	var found = Settings(100 * 1000000, 10, 0, false)
	text := env("MS_BENCH_TIME_MS")
	if text != null {
		found.target_nanoseconds = max(text.parse_int() or 100, 1) * 1000000
	}

	text := env("MS_BENCH_SAMPLES")
	if text != null {
		found.samples = max(text.parse_int() or 10, 1).to_uint64_wrapping()
	}

	text := env("MS_BENCH_ITERATIONS")
	if text != null {
		found.iterations = max(text.parse_int() or 0, 0)
	}

	text := env("MS_BENCH_PROFILE")
	if text != null and text == "1" {
		found.profile = true
	}
	return found
}

fn time_batch[F](body fn(var &F) Void!, var state &F, count Int) Int! {
	started := monotonic()
	for unused in 0..count {
		body(state)?
	}
	return ok(monotonic().difference(started).nanos)
}

fn next_count(count, elapsed, target Int) Int {
	scaled := count * target / max(elapsed, 1) * 12 / 10
	return min(max(scaled, count + 1), min(count * 100, max_iterations))
}
