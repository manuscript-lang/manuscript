// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// `conform diff`: the corpus observed under two ms binaries (or two build types) and compared directly.
import (
	Promise, promise from "@std/concurrency/promise.ms",

	cpu_jobs, tool_ms from "../lib.ms",
	Args, number, one from "./args.ms",
	Fixture from "./corpus.ms",
	observe, same from "./observe.ms",
	Filter, select from "./select.ms",
)

// The two sides compared: an ms and the build type it runs fixtures in, twice.
export type Sides {
	ms_a, type_a, ms_b, type_b String
}

// One line per fixture of `chunk`: `ok`, or `DIFF <id>`.
fn compare_chunk(sides &Sides, chunk &List[Fixture]) List[String] {
	var lines = List[String]()

	for fx in chunk {
		if same(
			observe(sides.ms_a, fx, sides.type_a), observe(sides.ms_b, fx, sides.type_b)
		) {
			lines.append("ok")
		} else {
			lines.append(f"DIFF {fx.id}")
		}
	}

	return lines
}

// The ids of the fixtures of `chosen` that the two sides observe differently.
export fn differing(
	sides &Sides, chosen &List[Fixture], jobs_wanted UInt
) List[String] {
	var jobs = jobs_wanted
	if jobs > 8 { jobs = 8 }
	if jobs < 1 { jobs = 1 }

	var chunks = List[List[Fixture]]()

	for worker in 0..jobs {
		mine := (0..chosen.length()).filter(index => index % jobs == worker).map(
			index => chosen[index].clone()
		)
		chunks.append(mine)
	}

	var tasks = List[Promise[List[String]]](reserve: jobs)

	for worker in 0..jobs {
		mine := chunks[worker].clone()
		each := sides.clone()
		tasks.append(promise(() => ok(compare_chunk(each, mine))))
	}

	var found = List[String]()
	for task in tasks {
		for line in task.wait().get_or(List[String]()) {
			if line != "ok" {
				found.append(line.slice(5, line.length()).clone())
			}
		}
	}
	found.sort()
	return found
}

export fn run_diff(root, corpus &String, filter &Filter, args &Args) Int {
	ms_a := one(args, "ms-a", tool_ms(root))
	ms_b := one(args, "ms-b", ms_a)
	type_a := one(args, "build-type-a", "Release")
	type_b := one(args, "build-type-b", type_a)

	if ms_a == ms_b and type_a == type_b {
		print(
			"conform diff: both sides are the same ms and build type; pass --ms-b or --build-type-b"
		)
		return 64
	}

	chosen := select(corpus, filter)
	different := differing(
		Sides(ms_a: ms_a, type_a: type_a, ms_b: ms_b, type_b: type_b), chosen,
		(number(args, "jobs", cpu_jobs()).to_uint64() or 1)
	)
	for id in different { print(f"DIFF {id}") }
	print(
		f"{chosen.length()} fixtures: {chosen.length() - different.length()} same, {different.length()} differ"
	)
	if different.is_empty() { return 0 }

	return 1
}
