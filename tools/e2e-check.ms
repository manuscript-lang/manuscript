// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// End-to-end verification suite for `ms`: CLI, C interop, caching, leak check,
// stdlib checks, LSP session replay, and repository tool self-tests.
// Usage: ms run tools/e2e-check.ms [-- --case <name>] [--list] [--jobs N]
import (
	Promise, promise from "@std/concurrency/promise.ms",
	create_directory, exists from "@std/os/fs.ms",
	args, working_directory from "@std/os/process.ms",
	monotonic from "@std/time.ms",

	check_cache from "./e2e/cache.ms",
	check_bench, check_c_abi, check_c_layout, check_c_link, check_debug_info, check_dl,
	check_leak, check_mir_verify, check_missing_tool, check_package, check_search_many,
	check_smoke, check_std_checkout, check_std_full, check_std_selftest,
	check_stdout_full, check_tool from "./e2e/cli.ms",
	list_lsp_cases, run_lsp_case from "./e2e/lsp.ms",
	cpu_jobs, host, note, tool_ms from "./lib.ms",
)

type CaseOutcome {
	name String
	ok Bool
	elapsed_ms Int
	detail String
}

type RunConfig {
	filter_case String
	list_only Bool
	jobs UInt
}

fn all_cases(root &String) List[String] {
	var cases = [
		"smoke_run", "cache_run", "c_abi_run", "c_link_run", "c_layout_run",
		"missing_tool", "debug_info", "leak_check", "std_full", "std_checkout",
		"std_selftest", "package_run", "bench_run", "mir_verify", "search_many",
		"stdout_closed", "lsp_sweep", "lsp_parity", "fuzz_syntax", "dl_Release",
		"dl_Debug", "example_check_accepts_current", "example_check_rejects_stale"
	]
	if host() == "linux" { cases.append("smoke_run_static") }
	if exists("/dev/full").get_or(false) { cases.append("stdout_full") }
	cases.extend(list_lsp_cases(root).map(n => f"lsp_{n}"))
	return cases
}

fn dispatch_core(ms, root, work, name &String) Void!? {
	if name == "smoke_run" { return check_smoke(ms, work, false) }
	if name == "smoke_run_static" { return check_smoke(ms, work, true) }
	if name == "cache_run" { return check_cache(ms, work) }
	if name == "c_abi_run" { return check_c_abi(ms, root, work) }
	if name == "c_link_run" { return check_c_link(ms, root, work) }
	if name == "c_layout_run" { return check_c_layout(ms, root, work) }
	if name == "missing_tool" { return check_missing_tool(ms, root, work) }
	if name == "debug_info" { return check_debug_info(ms, work) }
	if name == "leak_check" { return check_leak(ms, root, work) }

	return null
}

fn dispatch_cli(ms, root, work, name &String) Void!? {
	if name == "std_full" { return check_std_full(ms, work) }
	if name == "std_checkout" { return check_std_checkout(ms, root) }
	if name == "std_selftest" { return check_std_selftest(ms, root) }
	if name == "package_run" { return check_package(ms, work) }
	if name == "bench_run" { return check_bench(ms, work) }
	if name == "mir_verify" { return check_mir_verify(ms, root, work) }
	if name == "search_many" { return check_search_many(ms, work) }
	if name == "stdout_full" { return check_stdout_full(ms, work) }

	return null
}

fn dispatch_tools(ms, root, work_root, name &String) Void! {
	if name == "stdout_closed" {
		return check_tool(ms, root, "tools/stdout-closed-check.ms", [])
	}
	if name == "lsp_sweep" { return check_tool(ms, root, "tools/lsp-sweep.ms", []) }
	if name == "lsp_parity" { return check_tool(ms, root, "tools/lsp-parity.ms", []) }
	if name == "fuzz_syntax" {
		return check_tool(ms, root, "tools/fuzz-syntax-selftest.ms", [])
	}
	if name == "dl_Release" { return check_dl(ms, root, "Release") }
	if name == "dl_Debug" { return check_dl(ms, root, "Debug") }
	if name == "example_check_accepts_current" {
		return check_tool(
			ms, root, "tools/example-check.ms",
			["--", "tests/checks/examples/current.md"]
		)
	}
	if name == "example_check_rejects_stale" {
		return check_tool(
			ms, root, "tools/example-check.ms",
			["--", "tests/checks/examples/stale.md"], expect_fail: true
		)
	}
	if name.starts_with("lsp_") {
		return run_lsp_case(ms, root, work_root, name.slice(4, name.length()))
	}

	return error(Error(f"unknown e2e case: {name}"))
}

fn run_one(ms, root, work_root, name &String) CaseOutcome {
	started := monotonic()
	work := f"{work_root}/{name}"
	res := (
		dispatch_core(ms, root, work, name)
		or (
			dispatch_cli(ms, root, work, name)
			or dispatch_tools(ms, root, work_root, name)
		)
	)
	elapsed_ms := monotonic().difference(started).to_milliseconds()
	if res.is_error() {
		return CaseOutcome(
			name: name.clone(), ok: false, elapsed_ms: elapsed_ms,
			detail: res.err().message.clone()
		)
	}

	return CaseOutcome(name: name.clone(), ok: true, elapsed_ms: elapsed_ms, detail: "")
}

fn run_chunk(ms, root, work_root &String, chunk &List[String]) List[CaseOutcome] {
	return chunk.map(name => run_one(ms, root, work_root, name))
}

fn default_jobs() UInt {
	j := cpu_jobs().to_uint64() or 4
	if j > 4 { return 4 }
	if j < 1 { return 1 }

	return j
}

fn parse_config(words &List[String]) RunConfig {
	var filter_case = ""
	var list_only = false
	var jobs = default_jobs()
	var i UInt = 0

	while i < words.length() {
		w := words[i]
		i += 1

		if w == "--list" {
			list_only = true
		} else if w == "--case" and i < words.length() {
			filter_case = words[i].clone()
			i += 1
		} else if w == "--jobs" and i < words.length() {
			parsed := (words[i].parse_int() or 4).to_uint64() or 4
			jobs = if parsed < 1 { 1 } else { parsed }
			i += 1
		}
	}

	return RunConfig(filter_case: filter_case, list_only: list_only, jobs: jobs)
}

fn report_outcomes(tasks &List[Promise[List[CaseOutcome]]]) Int {
	var passed = 0
	var failed = 0

	for task in tasks {
		for outcome in task.wait().get() {
			if outcome.ok {
				passed += 1
				print(f"PASS {outcome.name} ({outcome.elapsed_ms}ms)")
			} else {
				failed += 1
				note(f"FAIL {outcome.name} ({outcome.elapsed_ms}ms)\n{outcome.detail}")
			}
		}
	}

	print(f"e2e: {passed}/{passed + failed}")
	if failed > 0 { return 1 }

	return 0
}

fn main() Int {
	root := working_directory().get()
	ms := tool_ms(root)
	cfg := parse_config(args())
	cases := all_cases(root)

	if cfg.list_only {
		for c in cases { print(c) }
		return 0
	}

	chosen := cases.filter(c => cfg.filter_case == "" or c == cfg.filter_case).map(
		c => c.clone()
	)

	if chosen.is_empty() {
		note(f"e2e-check: no case matching '{cfg.filter_case}'")
		return 1
	}

	work_root := f"{root}/.artifacts/e2e"
	void create_directory(work_root, recursive: true)

	jobs := if cfg.jobs > chosen.length() { chosen.length() } else { cfg.jobs }

	tasks := (0..jobs).map(
		w => {
			mine := (0..chosen.length()).filter(idx => idx % jobs == w).map(
				idx => chosen[idx].clone()
			)
			ms_c := ms.clone()
			root_c := root.clone()
			work_c := work_root.clone()
			return promise(() => ok(run_chunk(ms_c, root_c, work_c, mine)))
		}
	)

	return report_outcomes(tasks)
}
