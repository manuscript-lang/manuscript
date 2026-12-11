// ms: allow_effect std.clock.read
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run

// Realistic-program benchmark: builds the reference solutions of the small agent
// challenges (bench/agent/challenges/*/solutions) in Manuscript, Go and Rust, feeds
// each ~3 MB of its largest hidden stdin (repeated), checks that all three print
// identical output, and reports the minimum wall time in ms. Needs go and rustc on
// PATH. Unlike the kernels suite, these are ordinary parsing/string/map programs.
// Usage: ms run bench/perf/tools/workloads.ms [-- repeats]; MS picks the compiler;
// BENCH_OUTPUT keeps the evidence directory.
import (
	HashAlgorithm from "@std/crypto/crypto.ms",
	hex_encode from "@std/data/encoding.ms",
	JsonValue, parse from "@std/data/json.ms",
	arguments from "@std/os/env.ms",
	copy, create_directory, list, temporary from "@std/os/fs.ms",

	absolute,
	capture,
	dump,
	ensure_directory,
	env,
	file_sha256,
	finish,
	invalid,
	jint,
	jlist,
	jobject,
	jstr,
	ms_binary,
	must,
	read_text,
	repeats,
	run_in,
	sample,
	usage,
	write_text from "./lib.ms",
	Measured, header, measure, row, versions from "./workloads_measure.ms",
)

type Case {
	name, stdin String
}

fn largest_input(path &String) String! {
	cases := parse[List[Case]](read_text(path))
	if cases.is_error() { return invalid(f"cannot read {path}") }

	var best = ""
	for c in cases.get_or([]) {
		if c.stdin.length() > best.length() { best = c.stdin.clone() }
	}

	size := if not best.is_empty() { best.length() } else { 1 }
	copies := if 3000000 / size > 1 { 3000000 / size } else { 1 }
	return ok(best.repeat(copies))
}

fn evidence(dir, name &String, n Int, input &String, measured &Measured) Void {
	var samples = List[JsonValue]()

	for s in measured.samples {
		var one = Map[String, JsonValue]()
		one.add("trial", jint(s.trial))
		one.add("version", jstr(s.version.clone()))
		one.add("elapsed_ns", jint(s.elapsed_ns))
		samples.append(jobject(one))
	}

	var binaries = Map[String, JsonValue]()
	for v in versions() {
		binaries.add(v.clone(), jstr(file_sha256(f"{dir}/{v}/app")))
	}

	var doc = Map[String, JsonValue]()
	doc.add("name", jstr(name.clone()))
	doc.add("repeats", jint(n))
	doc.add("samples", jlist(samples))
	doc.add(
		"input_sha256", jstr(hex_encode(HashAlgorithm.Sha256.digest(input.to_bytes())))
	)
	doc.add(
		"output_sha256",
		jstr(hex_encode(HashAlgorithm.Sha256.digest(measured.expected.to_bytes())))
	)
	doc.add("binaries_sha256", jobject(binaries))
	write_text(f"{dir}/samples.json", dump(jobject(doc)))
}

fn run(work &String, n Int) String! {
	var rows = [header()]
	root := "bench/agent/challenges"

	for entry in list(root)? {
		if (
			not entry.name.starts_with("c")
			or not "01234".contains(entry.name.slice(1, 2))
		) {
			continue
		}

		name := entry.name.clone()
		dir := f"{work}/{name}"
		source := f"{root}/{name}"
		for sub in ["ms/src", "go", "rs"] {
			create_directory(f"{dir}/{sub}", recursive: true)?
		}
		copy("bench/agent/templates/ms/ms.toml", f"{dir}/ms/ms.toml")?
		copy(f"{source}/solutions/ms/main.ms.ref", f"{dir}/ms/src/main.ms")?
		copy(f"{source}/solutions/go/main.go.ref", f"{dir}/go/main.go")?
		copy(f"{source}/solutions/rust/main.rs.ref", f"{dir}/rs/main.rs")?
		void must(
			"go mod init", run_in(f"{dir}/go", env("GO", "go"), ["mod", "init", "x"])
		)?
		void must(
			"go build",
			run_in(
				f"{dir}/go", env("GO", "go"),
				["build", "-buildvcs=false", "-o", "app", "."]
			),
		)?
		void must(
			"rustc",
			capture(
				env("RUSTC", "rustc"),
				["-O", "-o", f"{dir}/rs/app", f"{dir}/rs/main.rs"]
			),
		)?
		void must(
			"ms build",
			run_in(f"{dir}/ms", ms_binary(), ["build", "ms.toml", "-o", "app"])
		)?

		input := largest_input(f"{source}/hidden/cases.json")?
		measured := measure(n, name, v => sample(f"{dir}/{v}/app", [], input))?
		evidence(dir, name.clone(), n, input, measured)
		rows.append(row(name, measured.samples))
	}

	// The table appears only once every workload has passed.
	write_text(f"{work}/table.txt", rows.join("\n") + "\n")
	return ok(rows.join("\n"))
}

fn main() Int {
	var n = 3
	args := arguments()

	if not args.is_empty() {
		if parsed := repeats(args[0]) {
			n = parsed
		} else {
			return usage("repeats must be a positive integer")
		}
	}

	keep := env("BENCH_OUTPUT", "")

	if keep != "" {
		ensure_directory(keep)
		return finish(run(absolute(keep), n))
	}

	tmp := temporary("workloads-").get()
	return finish(run(tmp.path(), n))
}
