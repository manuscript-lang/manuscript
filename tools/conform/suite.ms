// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// `conform suite`: replays the conformance corpus (Debug, Release, three-module fault
// traces), the command fixtures, the corpus lint, and the runner self-tests. Replaces
// the former cmake/Conform.cmake wrapper.
import (
	RunOptions, run from "@std/os/process.ms",

	note, tool_ms from "../lib.ms",
	Args, has, one from "./args.ms",
)

type SuiteCtx {
	ms, root String
}

type ReplayResult {
	ok Bool
	counted String
	missing Bool
}

fn find_count(output, name &String) ReplayResult {
	prefix := f"{name}: "

	for raw in output.split("\n") {
		line := raw.trim()
		if not line.starts_with(prefix) { continue }

		rest := line.slice(prefix.length(), line.length()).trim()
		slash := rest.index_of("/")
		if slash == null { continue }

		passed := rest.slice(0, slash)
		expected := rest.slice(slash + 1, rest.length())
		if passed.parse_int() == null or expected.parse_int() == null { continue }

		return ReplayResult(
			ok: passed == expected, counted: line.clone(), missing: false
		)
	}

	return ReplayResult(ok: false, counted: "", missing: true)
}

fn replay(
	ctx &SuiteCtx, name, build_type &String, extra_env &Map[String, String],
	run_args &List[String]
) ReplayResult {
	var settings = extra_env.clone()
	settings.add("MS", ctx.ms.clone())
	settings.add("CONFORM_BUILD_TYPE", build_type.clone())

	var argv = ["run"]
	argv.extend(run_args.map(a => a.clone()))

	res := run(ctx.ms, argv, RunOptions(cwd: ctx.root.clone(), env: settings)).wait()

	if res.is_error() {
		note(f"conform: failed to start {ctx.ms} run for {name}")
		return ReplayResult(ok: false, counted: "", missing: true)
	}

	out := res.get()
	stdout := (out.stdout.decode_utf8() or "").clone()
	stderr := (out.stderr.decode_utf8() or "").clone()
	found := find_count(stdout, name)

	if found.missing {
		note(
			f"conform: no {name} counts ({build_type}, child exit {out.exit_code}, "
			+ f"stdout {out.stdout.length()} bytes, stderr {out.stderr.length()} bytes)\n"
			+ f"ms {argv.join(" ")}\n{stderr}\n{stdout}"
		)
		return found
	}

	trimmed := stdout.trim()
	if trimmed != "" { print(trimmed) }

	if not found.ok {
		err := stderr.trim()
		if err != "" { note(err) }
	}

	return found
}

fn run_step(
	ctx &SuiteCtx, label &String, argv &List[String], extra_env &Map[String, String]
) Bool {
	res := run(ctx.ms, argv, RunOptions(cwd: ctx.root.clone(), env: extra_env.clone())).wait()

	if res.is_error() {
		note(f"conform: {label} failed to start")
		return false
	}

	out := res.get()
	stdout := (out.stdout.decode_utf8() or "").trim().clone()
	stderr := (out.stderr.decode_utf8() or "").trim().clone()

	if out.exit_code != 0 {
		note(f"conform: {label} failed\n{stdout}\n{stderr}")
		return false
	}

	if stdout != "" { print(stdout) }
	return true
}

// Replays all corpus phases; returns 0 if all match, 2 if some differ, 1 on missing
// count.
fn run_corpus_phases(ctx &SuiteCtx) Int {
	empty := Map[String, String]()
	var all_match = true

	for phase in ["parse", "check", "run", "test"] {
		r := replay(
			ctx, phase, "Debug", empty,
			["tools/conform-run.ms", "--", "--phase", phase.clone()]
		)
		if r.missing { return 1 }

		print(r.counted)
		if not r.ok { all_match = false }
	}

	rel := replay(
		ctx, "run", "Release", empty, ["tools/conform-run.ms", "--", "--phase", "run"]
	)
	if rel.missing { return 1 }

	print(f"{rel.counted} (Release)")
	if not rel.ok { all_match = false }

	var units_env = Map[String, String]()
	units_env.add("MS_UNITS", "3")

	faults := replay(
		ctx, "run", "Debug", units_env,
		["tools/conform-run.ms", "--", "--phase", "run", "--filter", "fault"]
	)
	if faults.missing { return 1 }

	print(f"{faults.counted} (three modules)")
	if not faults.ok { all_match = false }
	if all_match { return 0 }

	return 2
}

fn run_post_checks(ctx &SuiteCtx) Bool {
	empty := Map[String, String]()
	var ms_env = Map[String, String]()
	ms_env.add("MS", ctx.ms.clone())
	if not run_step(
		ctx, "corpus lint", ["run", "tools/conform.ms", "--", "lint"], ms_env
	) {
		return false
	}
	if not run_step(
		ctx, "tools/conform/expect_test.ms", ["test", "tools/conform/expect_test.ms"],
		empty
	) {
		return false
	}

	return run_step(
		ctx, "tools/conform/watch_test.ms", ["test", "tools/conform/watch_test.ms"],
		ms_env
	)
}

export fn run_suite(root &String, args &Args) Int {
	ctx := SuiteCtx(ms: tool_ms(root), root: root.clone())
	only := one(args, "only", "")
	enforce := has(args, "enforce")
	var corpus_status = 0

	if only != "commands" {
		corpus_status = run_corpus_phases(ctx)
		if corpus_status == 1 { return 1 }
	}

	cmds := replay(
		ctx, "commands", "Debug", Map[String, String](),
		["tools/command-fixtures.ms", "--", "check"]
	)
	if cmds.missing { return 1 }

	print(cmds.counted)

	if not cmds.ok {
		note("conform: the command fixtures above do not match")
		return 1
	}

	if only != "commands" and not run_post_checks(ctx) { return 1 }

	if enforce and corpus_status != 0 {
		note("conform: the corpus phases above do not match")
		return 1
	}

	return 0
}
