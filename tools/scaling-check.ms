// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.process.run
// ms: allow_effect std.fs.write

// Scaling gate (`make scaling-check`): generates inputs of 1k, 10k and 100k units and
// fails when work that should be linear grows faster. It compares ratios, never wall
// time: a shape fails when its time at 100k, minus the fixed start-up cost measured at
// 1k, exceeds BOUND times the same figure at 10k. Linear work gives about 10, n log n
// about 12, quadratic work about 100, so the default bound of 30 leaves room for cache
// effects and noisy runners. Compile shapes (long functions, many locals, long
// interpolation, many impls, many functions, many branches, big literals) run
// `ms check --only types` and `ms build --emit mir`; the runtime half runs tests/checks/scaling/containers.ms at 10k
// and 100k and compares each phase's own timing. A ratio over the bound is measured
// again (RETRIES times) and the lowest kept. An input that exceeds TIMEOUT seconds
// fails. MS names the ms to measure (default .artifacts/build/ci/src/cli/ms);
// SCALING_BOUND and SCALING_TIMEOUT override the limits. Usage: ms run
// tools/scaling-check.ms [-- shape...]
import (
	stdout from "@std/io/io.ms",
	arguments, working_directory from "@std/os/env.ms",
	temporary, write_file from "@std/os/fs.ms",
	RunOptions, run from "@std/os/process.ms",
	monotonic, seconds from "@std/time.ms",

	env, tool_ms from "./lib.ms",
)

fn long_function(n Int) String {
	var out = "export fn main() Int {\n    var t = 0\n"
	for i in 0..n { out += f"    t += {i}\n" }
	return out + "    return t % 256\n}\n"
}

fn many_locals(n Int) String {
	var out = "export fn main() Int {\n    a0 := 0\n"
	for i in 1..n { out += f"    a{i} := a{i - 1} + 1\n" }
	return out + f"    return a{n - 1} % 256\n\}\n"
}

fn long_interpolation(n Int) String {
	var out = "export fn main() Int {\n    x := 1\n    s := f\""
	for i in 0..n { out += "{x}a" }
	return out + "\"\n    return s.length() % 256\n}\n"
}

fn many_impls(n Int) String {
	var out = ""
	for i in 0..n {
		out += f"type T{i} \{\n\tv Int\n\}\nfn T{i}.get() Int \{\n\treturn self.v + {i}\n\}\n\n"
	}
	return out + "export fn main() Int {\n    return T0(1).get() % 256\n}\n"
}

fn many_functions(n Int) String {
	var out = ""
	for i in 0..n { out += f"fn f{i}(x Int) Int \{\n    return x + {i}\n\}\n\n" }
	return out + "export fn main() Int {\n    return f0(1) % 256\n}\n"
}

fn many_branches(n Int) String {
	var out = "export fn main() Int {\n    var t = 0\n    var x = 1\n"
	for i in 0..n { out += f"    if x > {i} \{\n        t += 1\n    \} else \{\n        t += 2\n    \}\n" }
	return out + "    return t % 256\n}\n"
}

// Owners held across calls in one test: the unwind pass registers each once.
fn test_owners(n Int) String {
	var out = TEST_PRELUDE.clone()
	for i in 0..n {
		out += f"    xs{i} List[Int] := [{i}, 2]\n    run(() => sink(xs{i}.length()))\n"
	}
	return out + "}\n"
}

// The same with a branch after every statement: registrations cross blocks.
fn test_branches(n Int) String {
	var out = TEST_PRELUDE.clone()
	for i in 0..n {
		out += f"    xs{i} List[Int] := [{i}, 2]\n    run(() => sink(xs{i}.length()))\n    if opaque({i}) > 1000000 \{\n        sink(1)\n    \}\n"
	}
	return out + "}\n"
}

// A long loop-free function built with LLVM: its instruction selection must stay off
// the cubic path (#3928).
fn release_loopfree(n Int) String {
	var out = "fn id[T](move x T) T {\n    return x\n}\n\nfn opaque_text(a Int) String {\n    if a > 1000000 { return opaque_text(a - 1) }\n    return \"x\"\n}\n\nexport fn main() Int {\n    var t = 0\n"
	for i in 0..n {
		out += f"    t += id({i})\n    if id(opaque_text({i})).length() > 100 \{ t += 1 \}\n"
	}
	return out + "    return t % 256\n}\n"
}

// One map changed by every statement: the builder's value lookups and the LLVM
// emitter's slot analysis must not scan the whole function per statement.
fn map_adds(n Int) String {
	var out = "export fn main() Int {\n    var m = Map[String, Int]()\n"
	for i in 0..n { out += f"    m.add(\"k{i}\", {i})\n" }
	return out + "    return m.length() % 256\n}\n"
}

fn big_literal(n Int) String {
	var out = "export fn main() Int {\n    xs := [0"
	for i in 1..n { out += f", {i}" }
	return out + "]\n    return xs.length() % 256\n}\n"
}

// The generator of each shape.
fn generators() Map[String, fn(Int) String] {
	return {
		"long_function": long_function,
		"many_locals": many_locals,
		"long_interpolation": long_interpolation,
		"many_impls": many_impls,
		"many_functions": many_functions,
		"many_branches": many_branches,
		"test_owners": test_owners,
		"test_branches": test_branches,
		"release_loopfree": release_loopfree,
		"map_adds": map_adds,
		"release_map_adds": map_adds,
		"big_literal": big_literal
	}
}

// Source of `shape` with `n` units; empty for a shape that is not known.
fn generate(shape String, n Int) String {
	make := generators().get(shape)
	if make == null { return "" }

	return make(n)
}

// The program every test shape starts with.
TEST_PRELUDE := "fn sink(n Int) Void {\n    if n > 1000000 { sink(n - 1) }\n}\n\nfn opaque(a Int) Int {\n    if a > 1000000 { return opaque(a - 1) }\n    return a % 7\n}\n\nfn run(g fn() Void) Void {\n    g()\n}\n\ntest \"scaling\" {\n"
// Extra measurements of a shape whose ratio is over the bound.
RETRIES := 2
SHAPES := [
	"long_function", "many_locals", "long_interpolation", "many_impls",
	"many_functions", "many_branches", "big_literal", "test_owners", "test_branches",
	"release_loopfree", "map_adds", "release_map_adds"
]

// The input sizes of a shape: three that grow by 10, or fewer and smaller for a shape
// that builds with LLVM, which is costly per unit. The Release shape stays above the
// size where a loop-free function skips optimization (about 700 statements), so its
// time is one regime. A test shape has one size and only has to pass: its test holds
// hundreds of owners live across calls and branches, which overflowed the test's task
// stack when every block registered every live owner (#3979), and linear code fits.
fn sizes(shape String) List[Int] {
	if shape == "test_owners" or shape == "test_branches" { return [400] }
	if shape == "release_loopfree" or shape == "release_map_adds" {
		return [800, 1600, 6400]
	}

	return [1000, 10000, 100000]
}

// The commands that measure a shape, each with its arguments after the file.
fn commands(shape String) List[List[String]] {
	if shape == "release_loopfree" or shape == "release_map_adds" {
		return [["build", "--build-type", "Release", "-o", "OUT"]]
	}
	return [["check", "--only", "types"], ["build", "--emit", "mir"]]
}

// Seconds `ms <command> <file> [extra]` took, or -1.0 when it failed or hit the
// timeout.
fn measure(ms, command, file String, extra List[String], limit Int) Float {
	var args = [command.clone(), file.clone()]

	for e in extra {
		if e == "OUT" {
			args.append(f"{file}.out")
		} else {
			args.append(e.clone())
		}
	}

	options := RunOptions(timeout: seconds(limit))
	started := monotonic()
	ran := run(ms.clone(), args, options).wait()
	took := (monotonic().difference(started).to_nanoseconds().to_float() / 1000000000.0)
	if ran.is_error() { return -1.0 }
	if ran.get().exit_code != 0 { return -1.0 }

	return took
}

// The growth ratio of `big` over `mid` once `base` is removed; `floor` keeps a
// sub-noise `mid` from inflating it.
fn growth(base, mid, big, floor Float) Float {
	var denominator = mid - base
	if denominator < floor { denominator = floor }
	return (big - base) / denominator
}

fn say(text String) Void {
	void stdout().write(text.clone()).get()
}

fn show(ratio Float) String {
	tenths := (ratio * 10.0).truncate_to_int() or 0
	return f"{tenths / 10}.{tenths % 10}x"
}

// What the gate counted so far.
type Tally {
	checked, failures Int
}

// One command to time on a shape's three generated files.
type Job {
	ms, command String
	files, extra List[String]
	limit Int
}

fn time_of(job Job, index Int) Float {
	return measure(
		job.ms.clone(),
		job.command.clone(),
		job.files[index].clone(),
		job.extra.clone(),
		job.limit,
	)
}

// A test shape has one size and only has to pass.
fn check_test_shape(var tally Tally, job Job, shape String, units Int) Void {
	took := measure(job.ms.clone(), "test", job.files[0].clone(), [], job.limit)
	tally.checked += 1

	if took >= 0.0 {
		say(f"{shape} test: {units} units {took}s\n")
		return
	}

	tally.failures += 1
	say(
		f"fail: {shape} did not pass at {units} units within {job.limit}s; run ms test on the generated input\n"
	)
}

// The growth ratio of the job, measured again up to RETRIES times while it is over
// `shape_bound` (a wall-clock ratio just over the bound is usually runner noise; a
// quadratic pass is near 100x), keeping the best so only a ratio that stays high fails.
fn settled_ratio(job Job, small, mid, big, shape_bound Float) Float {
	var ratio = growth(small, mid, big, 0.05)

	for attempt in 0..RETRIES {
		if ratio <= shape_bound { break }

		s2 := time_of(job, 0)
		m2 := time_of(job, 1)
		b2 := time_of(job, 2)
		if s2 < 0.0 or m2 < 0.0 or b2 < 0.0 { continue }

		retry := growth(s2, m2, b2, 0.05)
		if retry < ratio { ratio = retry }
	}

	return ratio
}

// One command on one shape: time three sizes and compare their growth with the bound.
fn check_command(
	var tally Tally,
	job Job,
	shape String,
	sizes_of List[Int],
	bound Float,
) Void {
	// The smallest input is the fixed cost, and its first run pays for starting the
	// tools a build uses: take the faster of two.
	first := time_of(job, 0)
	again := time_of(job, 0)
	small := if again >= 0.0 and (again < first or first < 0.0) { again } else { first }
	mid := time_of(job, 1)
	big := time_of(job, 2)
	tally.checked += 1

	command := job.command

	if small < 0.0 or mid < 0.0 or big < 0.0 {
		tally.failures += 1
		say(
			f"fail: {shape} {command} did not finish within {job.limit}s or exited nonzero; run ms {command} on the generated input\n"
		)
		return
	}

	// Linear work gives (big - small) / (mid - small) of the sizes' growth, about 11
	// for 1k, 10k and 100k, where the bound is 30; the bound follows the sizes.
	growth_of_sizes := (
		(sizes_of[2] - sizes_of[0]).to_float()
		/ (sizes_of[1] - sizes_of[0]).to_float()
	)
	shape_bound := bound * growth_of_sizes / 11.0
	ratio := settled_ratio(job, small, mid, big, shape_bound)
	say(
		f"{shape} {command}: {sizes_of[0]} {small}s {sizes_of[1]} {mid}s {sizes_of[2]} {big}s ratio {show(ratio)}\n"
	)

	if ratio > shape_bound {
		tally.failures += 1
		say(
			f"fail: {shape} {command} grew {show(ratio)} from {sizes_of[1]} to {sizes_of[2]} units (bound {shape_bound}x); find the pass that rescans per unit and give it an index-anchored side table\n"
		)
	}
}

// What every shape is checked with.
type Settings {
	ms, directory String
	bound Float
	limit Int
}

// One shape: write its inputs, then time each command that measures it.
fn check_shape(var tally Tally, cfg Settings, shape String) Void {
	var files = List[String]()
	sizes_of := sizes(shape.clone())

	for n in sizes_of {
		file := f"{cfg.directory}/{shape}_{n}.ms"
		void write_file(file, generate(shape, n)).wait().get()
		files.append(file)
	}

	if sizes_of.length() == 1 {
		job := Job(
			ms: cfg.ms.clone(),
			command: "test",
			files: files,
			extra: [],
			limit: cfg.limit,
		)
		check_test_shape(tally, job, shape, sizes_of[0])
		return
	}

	for spec in commands(shape.clone()) {
		extra List[String] := spec.slice(1, spec.length()).clone().get_or([])
		job := Job(
			ms: cfg.ms.clone(),
			command: spec[0].clone(),
			files: files.clone(),
			extra: extra,
			limit: cfg.limit,
		)
		check_command(tally, job, shape, sizes_of, cfg.bound)
	}
}

// The container program's phases at 10k and 100k: each phase's growth must stay in
// bound.
fn check_containers(var tally Tally, ms, root String, bound Float, limit Int) Void {
	program := f"{root}/tests/checks/scaling/containers.ms"
	mid := run_phases(ms.clone(), program.clone(), 10000, limit)
	big := run_phases(ms.clone(), program.clone(), 100000, limit)
	tally.checked += 1

	if mid.is_empty() or big.is_empty() {
		tally.failures += 1
		say(
			"fail: tests/checks/scaling/containers.ms did not run; run it with ms run --build-type Debug\n"
		)
	}

	for entry in mid.entries() {
		name := entry.key.clone()
		if not big.contains(name.clone()) { continue }

		ratio := growth(
			0.0,
			mid[name.clone()].to_float(),
			big[name.clone()].to_float(),
			1000000.0,
		)
		say(
			f"{name}: 10k {mid[name.clone()] / 1000}us 100k {big[name.clone()] / 1000}us ratio {show(ratio)}\n"
		)
		tally.checked += 1

		if ratio > bound {
			tally.failures += 1
			say(f"fail: {name} grew {show(ratio)} from 10k to 100k (bound {bound}x)\n")
		}
	}
}

fn main() Int {
	root := working_directory().get()
	ms := tool_ms(root.clone())
	bound := env("SCALING_BOUND", "30").parse_float() or 30.0
	limit := env("SCALING_TIMEOUT", "300").parse_int() or 300
	var shapes = arguments().map(a => a.clone())
	compile_only := shapes.length() > 0
	if shapes.is_empty() { shapes = SHAPES.clone() }

	scratch := temporary("ms-scaling-").get()
	var tally = Tally(checked: 0, failures: 0)
	cfg := Settings(
		ms: ms.clone(),
		directory: scratch.path(),
		bound: bound,
		limit: limit,
	)
	for shape in shapes {
		check_shape(tally, cfg, shape)
	}
	if not compile_only { check_containers(tally, ms, root, bound, limit) }
	say(f"checked {tally.checked} measurements, {tally.failures} failing\n")
	if tally.checked == 0 or tally.failures > 0 { return 1 }

	return 0
}

// Phase name to nanoseconds from one run of the container program at size `n`; empty
// when it failed.
fn run_phases(ms, program String, n, limit Int) Map[String, Int] {
	var phases = Map[String, Int]()
	ran := run(
		ms.clone(),
		["run", program.clone(), "--build-type", "Debug", "--", f"{n}"],
		RunOptions(timeout: seconds(limit * 4)),
	).wait()
	if ran.is_error() { return phases }
	if ran.get().exit_code != 0 { return phases }

	for line in (ran.get().stdout.decode_utf8() or "").split("\n") {
		parts := line.split(" ")
		if parts.length() != 2 { continue }

		phases[parts[0].clone()] = parts[1].parse_int() or 0
	}

	return phases
}
