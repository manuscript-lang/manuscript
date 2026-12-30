// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run

// End-to-end CLI, C-interop, stdlib, leak, debug-info, and tool self-test checks.
// Replaces cmake/CliChecks.cmake and the CLI tests previously registered in CTest.
import (
	env_vars from "@std/os/env.ms",
	CopyOptions, GlobOptions, append_file, copy, create_directory, exists, glob,
	remove from "@std/os/fs.ms",
	which from "@std/os/process.ms",
	compile from "@std/regex.ms",

	host from "../lib.ms",
	CmdResult, bin_name, clean_dir, exec_cmd, expect_has, file_uri, find_cc, must_cmd,
	normalize_lf, path_sep, read_text_file, tool_path, write_text from "./helpers.ms",
)

LEAK_FIXTURES List[String] := [
	"lang/records/bind-collection-resource-read-in-place",
	"lang/interfaces/interface-box-freed-with-resource",
	"lang/stdlib/net-close-releases-socket", "lang/closures/call-depth.test",
	"lang/faults/faulting-close-in-list-releases-buffer.test",
	"lang/lists/pipe-flow.test", "lang/stdlib/promise-semantics.test",
	"lang/interfaces/interface-views.test", "lang/misc/recursive-types.test",
	"lang/stdlib/tree.test", "lang/stdlib/collections.test",
	"lang/stdlib/yaml-regressions.test",
	"lang/ownership/source-borrowed-wrapper-temporary-cleanup.test",
	"lang/stdlib/map-get-or-release", "lang/stdlib/map-handle-values",
	"lang/stdlib/sorted-map-uncopyable-values",
	"lang/faults/faulting-close-releases-parts.test",
	"lang/stdlib/http-exchange-helpers.test", "lang/stdlib/http-close-drains",
	"lang/stdlib/http-fault-handler-frees-exchange-view",
	"lang/stdlib/promise-closes-captured-pipe",
	"lang/stdlib/cancelled-file-read-frees-buffer",
	"lang/stdlib/cancelled-dns-query-frees-state",
	"lang/stdlib/cancelled-serve-start-frees-handler",
	"lang/stdlib/cancelled-tls-handshake-frees-state",
	"lang/stdlib/dying-receiver-takes.test", "lang/misc/owned-array.test"
]

fn check_both_backends(ms, work, expected &String, extra_args &List[String]) Void! {
	empty := Map[String, String]()

	for bt in ["Debug", "Release"] {
		var argv = ["run", "--build-type", bt.clone()]
		argv.extend(extra_args.map(a => a.clone()))

		r := exec_cmd(ms, argv, work, empty)?
		got := normalize_lf(r.stdout)
		if r.code != 0 or got != expected {
			return error(Error(
				f"{bt}: exit {r.code}\n--- expected\n{expected}--- got\n{got}{r.stderr}"
			))
		}
	}
}

export fn check_smoke(ms, work &String, is_static Bool) Void! {
	clean_dir(work)
	write_text(f"{work}/smoke.ms", "fn main() Int {\n    return 7\n}\n")

	var argv = ["run"]
	if is_static { argv.append("--static") }
	argv.append(f"{work}/smoke.ms")

	r := exec_cmd(ms, argv, work, Map[String, String]())?
	if r.code != 7 {
		return error(
			Error(
				f"smoke exited with {r.code}, expected 7\n{r.stdout}{r.stderr}"
			)
		)
	}
}

export fn check_c_abi(ms, root, work &String) Void! {
	clean_dir(work)

	cc := find_cc()?
	src := f"{root}/tests/checks/c-abi"
	empty := Map[String, String]()
	void must_cmd(
		"compile shapes.c", cc,
		["-c", "-O1", f"{src}/shapes.c", "-o", f"{work}/shapes.o"], work, empty
	)?

	expected := normalize_lf(read_text_file(f"{src}/expected.txt")?)
	check_both_backends(
		ms, work, expected, ["--link", f"{work}/shapes.o", f"{src}/main.ms"]
	)?
}

export fn check_c_layout(ms, root, work &String) Void! {
	clean_dir(work)

	cc := find_cc()?
	src := f"{root}/tests/checks/c-layout"
	empty := Map[String, String]()
	c_file := if host() == "windows" { "layout_windows.c" } else { "layout_posix.c" }
	bin := f"{work}/{bin_name("layout")}"
	void must_cmd(
		f"compile {c_file}", cc, [f"{src}/{c_file}", "-o", bin.clone()], work, empty
	)?

	out := must_cmd(c_file, bin, [], work, empty)?
	expected := normalize_lf(out.stdout)
	check_both_backends(ms, work, expected, [f"{src}/main.ms"])?
}

export fn check_c_link(ms, root, work &String) Void! {
	if exists(work).get_or(false) { void remove(work, recursive: true).get() }

	cc := find_cc()?
	src := f"{root}/tests/checks/c-link"
	void copy(src, work, options: CopyOptions(recursive: true)).get()

	empty := Map[String, String]()
	for obj in ["greet", "extra"] {
		void must_cmd(
			f"compile {obj}.c", cc,
			["-c", "-O1", f"{work}/native/{obj}.c", "-o", f"{work}/native/{obj}.o"],
			work, empty
		)?
	}

	h := host()
	other := if h == "windows" { "linux" } else { "windows" }
	void append_file(
		f"{work}/ms.toml",
		f"\n[link.{h}]\nfiles = [\"native/extra.o\"]\n\n[link.{other}]\nfiles = [\"native/missing.o\"]\n",
	).wait()?

	expected := normalize_lf(read_text_file(f"{src}/expected.txt")?)
	check_both_backends(ms, work, expected, ["ms.toml"])?
}

export fn check_missing_tool(ms, root, work &String) Void! {
	clean_dir(work)

	program := f"{root}/tools/repo-check.ms"
	var llvm_env = Map[String, String]()
	llvm_env.add("MS_LLVM", f"{work}/no-such-libLLVM")

	r1 := exec_cmd(
		ms, ["run", "--build-type", "Release", program.clone()], work, llvm_env
	)?
	if (
		r1.code != 1 or not r1.stderr.contains("cannot load the LLVM library")
		or not r1.stderr.contains("MS_LLVM")
	) {
		return error(Error(f"missing LLVM: status {r1.code}\n{r1.stdout}{r1.stderr}"))
	}

	var cl_env = Map[String, String]()
	cl_env.add("MS_CRANELIFT", f"{work}/no-such-libcranelift")

	r2 := exec_cmd(ms, ["run", "--build-type", "Debug", program.clone()], work, cl_env)?
	if r2.code != 1 or not r2.stderr.contains("no-such-libcranelift") {
		return error(
			Error(
				f"missing Cranelift: status {r2.code}\n{r2.stdout}{r2.stderr}"
			)
		)
	}
}

fn find_lldb() String? {
	found := which("lldb")
	if found != null { return found.clone() }

	for path in ["/opt/homebrew/opt/llvm/bin/lldb", "/usr/local/opt/llvm/bin/lldb"] {
		if exists(path).get_or(false) { return path.clone() }
	}
	return null
}

export fn check_debug_info(ms, work &String) Void! {
	clean_dir(work)
	write_text(
		f"{work}/probe.ms",
		"fn work(a Int, b Int) Int {\n    var t = 0\n    for i in 0..a {\n        t += i * b + a\n        t += i % 7\n        t += i * i - b\n        if t > 1000000 { t = t / 3 }\n    }\n    return t\n}\n\nfn main() Int {\n    c := work(40, 5)\n    print(f\"{c}\")\n    return 0\n}\n",
	)

	probe_bin := f"{work}/{bin_name("probe")}"
	empty := Map[String, String]()
	void must_cmd(
		"ms build probe.ms",
		ms,
		[
			"build", "--build-type", "debug", "-o", probe_bin.clone(),
			f"{work}/probe.ms"
		],
		work,
		empty,
	)?

	lldb := find_lldb()
	gdb := which("gdb")
	var dbg = ""
	var argv = List[String]()

	if lldb != null {
		dbg = lldb.clone()
		argv = [
			"-b", "-o", "breakpoint set -n work", "-o", "run", "-o", "frame variable",
			"-o", "bt", probe_bin.clone()
		]
	} else if gdb != null {
		dbg = gdb.clone()
		argv = [
			"-batch", "-ex", "break work", "-ex", "run", "-ex", "info args", "-ex",
			"bt", probe_bin.clone()
		]
	} else {
		return error(Error("debug_info requires lldb or gdb on PATH"))
	}

	r := exec_cmd(dbg, argv, work, empty, timeout_secs: 120)?
	combined := f"{r.stdout}{r.stderr}"
	for needle in ["a = 40", "b = 5", "probe.ms:13"] {
		expect_has(combined, needle, "debug_info")?
	}
}

fn find_allocated_val(stderr &String) String? {
	for line in normalize_lf(stderr).split("\n") {
		trimmed := line.trim()

		if trimmed.starts_with("allocated") and trimmed.contains(":") {
			parts := trimmed.split(":")
			if parts.length() >= 2 { return parts[1].trim().clone() }
		}
	}

	return null
}

fn check_leak_one(ms, root, work, name &String, env_map &Map[String, String]) String?! {
	is_test := name.ends_with(".test")
	rel := if is_test { name.slice(0, name.length() - 5) } else { name.clone() }
	parts := rel.split("/")
	base := parts[parts.length() - 1]
	src := f"{work}/{base}.ms"
	void copy(f"{root}/tests/{rel}.ms", src, options: CopyOptions(replace: true)).get()

	var res = CmdResult(code: 0, stdout: "", stderr: "")

	if is_test {
		res = exec_cmd(ms, ["test", src.clone()], work, env_map)?
	} else {
		bin := f"{work}/{bin_name(base)}"
		build_res := exec_cmd(
			ms, ["build", src.clone(), "-o", bin.clone()], work, env_map
		)?
		if build_res.code != 0 {
			return ok(f"{name}: build failed\n{build_res.stdout}{build_res.stderr}")
		}

		res = exec_cmd(bin, [], work, env_map, timeout_secs: 120)?
	}

	if res.code != 0 {
		return ok(f"{name}: exited with {res.code}\n{res.stdout}{res.stderr}")
	}

	val := find_allocated_val(res.stderr)
	if val == null { return ok(f"{name}: no allocator stats printed\n{res.stderr}") }
	if val != "0" {
		return ok(f"{name}: {val} still allocated at exit\n{res.stderr}")
	}

	return ok(null)
}

export fn check_leak(ms, root, work &String) Void! {
	clean_dir(work)

	var env_map = Map[String, String]()
	env_map.add("MS_FREE_AT_EXIT", "1")
	env_map.add("MS_HEAP_STATS", "1")

	var failures = List[String]()

	for name in LEAK_FIXTURES {
		problem := check_leak_one(ms, root, work, name, env_map)?
		if problem != null { failures.append(problem.clone()) }
	}

	if not failures.is_empty() {
		return error(Error(f"leaks:\n{failures.join("\n")}"))
	}
}

fn find_git(var env_map &Map[String, String]) String! {
	if host() == "windows" {
		pf := (
			env_vars().get_or(Map[String, String]()).get("ProgramFiles")
			or "C:\\Program Files"
		).clone()
		win_git := f"{pf}\\Git\\cmd\\git.exe"

		if exists(win_git).get_or(false) {
			env_map.add("PATH", f"{pf}\\Git\\cmd{path_sep()}{tool_path()}")
			return ok(win_git)
		}
	}

	found := which("git")
	if found != null { return ok(found.clone()) }

	return error(Error("git is needed for package_run"))
}

fn init_package_repo(git_path, pkg_dir &String, env_map &Map[String, String]) Void! {
	write_text(f"{pkg_dir}/ms.toml", "[project]\nname = \"greet\"\nsource = \"src\"\n")
	write_text(
		f"{pkg_dir}/src/greet.ms", "export fn hello() String {\n    return \"hi\"\n}\n"
	)
	void must_cmd("git init", git_path, ["init", "-q", "."], pkg_dir, env_map)?
	void must_cmd("git add", git_path, ["add", "-A"], pkg_dir, env_map)?
	void must_cmd(
		"git commit",
		git_path,
		[
			"-c", "user.name=ms", "-c", "user.email=ms@example.invalid", "-c",
			"commit.gpgsign=false", "commit", "-q", "-m", "package"
		],
		pkg_dir,
		env_map,
	)?
	void must_cmd(
		"git tag", git_path,
		["-c", "user.name=ms", "-c", "user.email=ms@example.invalid", "tag", "v1.0.0"],
		pkg_dir, env_map
	)?
}

fn verify_package_add(ms, proj_dir, url &String, env_map &Map[String, String]) Void! {
	void must_cmd("ms init", ms, ["init", "."], proj_dir, env_map)?

	add_out := must_cmd(
		"ms add", ms, ["add", url.clone(), "--tag", "v1.0.0", "--as", "@greet"],
		proj_dir, env_map
	)?
	expect_has(add_out.stdout, "@greet", "add output")?

	manifest := read_text_file(f"{proj_dir}/ms.toml")?
	expect_has(manifest, "[dependencies]", "manifest")?
	expect_has(manifest, "\"@greet\"", "manifest")?
	if not exists(f"{proj_dir}/ms.lock").get_or(false) {
		return error(Error("ms add wrote no ms.lock"))
	}

	expect_has(read_text_file(f"{proj_dir}/ms.lock")?, "v1.0.0", "lock")?
}

export fn check_package(ms, work &String) Void! {
	clean_dir(work)

	pkg_dir := f"{work}/pkg"
	proj_dir := f"{work}/proj"
	void create_directory(f"{pkg_dir}/src", recursive: true).get()
	void create_directory(proj_dir, recursive: true).get()

	var env_map = Map[String, String]()
	env_map.add("MANUSCRIPT_CACHE_DIR", f"{work}/cache")

	git_path := find_git(env_map)?
	init_package_repo(git_path, pkg_dir, env_map)?
	verify_package_add(ms, proj_dir, file_uri(pkg_dir), env_map)?
	void must_cmd("ms install", ms, ["install"], proj_dir, env_map)?
	void must_cmd("ms remove", ms, ["remove", "@greet"], proj_dir, env_map)?
	if read_text_file(f"{proj_dir}/ms.toml")?.contains("@greet") {
		return error(Error("ms remove left @greet in ms.toml"))
	}
}

fn verify_bench_json(stdout &String) Void! {
	for needle in ["sum_to_1000", "\"stats\"", "\"median_ns\""] {
		expect_has(stdout, needle, "bench json")?
	}

	re := compile("\"median_ns\": *([0-9.eE+-]+)")?
	groups := re.capture(stdout)
	if groups.length() < 2 {
		return error(Error(f"bench json missing median_ns number:\n{stdout}"))
	}

	median := groups[1]
	zero_re := compile("^0(\\.0*)?$")?
	if median == "" or zero_re.matches(median) {
		return error(Error(
			f"bench reported median '{median}' ns: work was optimized away\n{stdout}"
		))
	}
}

fn verify_bench_profile(ms, work &String, empty &Map[String, String]) Void! {
	prof_json := must_cmd(
		"ms bench --profile --json", ms,
		["bench", "sum_bench.ms", "--filter", "clone_work", "--profile", "--json"],
		work, empty
	)?
	for needle in [
		"\"profile\"", "\"clone_items\"", "\"mir_ops\"", "\"allocations\"",
		"\"allocated_bytes\"", "\"clones\""
	] {
		expect_has(prof_json.stdout, needle, "bench profile json")?
	}

	prof_text := must_cmd(
		"ms bench --profile",
		ms,
		[
			"bench", "sum_bench.ms", "--filter", "clone_work", "--profile",
			"--build-type", "Debug"
		],
		work,
		empty,
	)?
	for needle in ["function", "mir_ops", "clones", "clone_items"] {
		expect_has(prof_text.stdout, needle, "bench profile text")?
	}
}

export fn check_bench(ms, work &String) Void! {
	clean_dir(work)
	write_text(
		f"{work}/sum_bench.ms",
		"type Input {\n    count Int\n}\n\nfn make_fixture() Input {\n    return Input(count: 1000)\n}\n\nfn clone_items(s &String, n Int) List[String] {\n    var out = List[String]()\n    for i in 0..n {\n        out.append(s.clone())\n    }\n    return out\n}\n\nbench \"sum_to_1000\" per 1000 {\n    var total = 0\n    for i in 0..fixture.count {\n        total += i\n    }\n    total\n}\n\nbench \"clone_work\" {\n    base := f\"heap-string-{fixture.count}-payload-bytes\"\n    items := clone_items(base, 12)\n    items.length()\n}\n",
	)

	empty := Map[String, String]()
	out := must_cmd(
		"ms bench",
		ms,
		[
			"bench", "sum_bench.ms", "--filter", "sum_to_1000", "--time", "1ms",
			"--samples", "2", "--json"
		],
		work,
		empty,
	)?
	verify_bench_json(out.stdout)?
	verify_bench_profile(ms, work, empty)?

	list_out := must_cmd(
		"ms bench --list", ms, ["bench", "sum_bench.ms", "--list"], work, empty
	)?
	expect_has(list_out.stdout, "sum_to_1000", "bench list")?
}

export fn check_mir_verify(ms, root, work &String) Void! {
	clean_dir(work)
	void must_cmd(
		"mir_verify",
		ms,
		[
			"build", "--emit", "mir", "--opt",
			f"{root}/tests/checks/mir-verify/map-calls.ms", "-o",
			f"{work}/map-calls.mir"
		],
		work,
		Map[String, String](),
	)?
}

export fn check_search_many(ms, work &String) Void! {
	clean_dir(work)

	for n in 1..131 {
		s := f"{n}"
		pad := if s.length() == 1 { f"00{s}" } else if s.length() == 2 { f"0{s}" } else { s.clone() }
		write_text(f"{work}/f{pad}.ms", f"fn probe_{pad}() Void \{\n    return\n\}\n")
	}

	out := must_cmd(
		"search_many", ms, ["search", "probe_", "--json"], work, Map[String, String]()
	)?
	expect_has(out.stdout, "\"project_total\": 130,", "search_many")?
	if out.stderr != "" {
		return error(Error(f"unexpected notice:\n{out.stderr}"))
	}
}

export fn check_stdout_full(ms, work &String) Void! {
	if not exists("/dev/full").get_or(false) { return ok() }

	clean_dir(work)

	empty := Map[String, String]()

	for argv in [["--version"], ["dev", "doc"], ["check", "--help"]] {
		var sh_args = [
			"-c", "p=\"$1\"; shift; \"$p\" \"$@\" >/dev/full", "_", ms.clone()
		]
		sh_args.extend(argv.map(a => a.clone()))

		r := exec_cmd("sh", sh_args, work, empty)?
		if r.code == 0 {
			return error(Error(f"ms {argv.join(" ")} succeeded with /dev/full stdout"))
		}

		expect_has(
			r.stderr, "cannot write to standard output", f"stdout_full {argv.join(" ")}"
		)?
	}
}

export fn check_std_full(ms, work &String) Void! {
	clean_dir(work)
	write_text(f"{work}/main.ms", "fn main() Void {\n    return\n}\n")
	void must_cmd(
		"std_full", ms, ["check", "--only", "types", f"{work}/main.ms", "--std"], work,
		Map[String, String]()
	)?
}

export fn check_std_checkout(ms, root &String) Void! {
	stdlib := f"{root}/src/stdlib"
	var argv = ["check", "--only", "types"]
	for entry in glob(stdlib, GlobOptions(patterns: ["**/*.ms"])).get_or([]) {
		argv.append(f"{stdlib}/{entry.path}")
	}
	void must_cmd("std_checkout", ms, argv, root, Map[String, String]())?
}

export fn check_std_selftest(ms, root &String) Void! {
	stdlib := f"{root}/src/stdlib"
	var argv = ["test"]
	for entry in glob(stdlib, GlobOptions(patterns: ["**/*_test.ms"])).get_or([]) {
		argv.append(f"{stdlib}/{entry.path}")
	}
	void must_cmd("std_selftest", ms, argv, root, Map[String, String]())?
}

export fn check_dl(ms, root, build_type &String) Void! {
	void must_cmd(
		f"dl_{build_type}",
		ms,
		[
			"test", f"{root}/tests/checks/dl/dl_test.ms", "--build-type",
			build_type.clone()
		],
		root,
		Map[String, String](),
	)?
}

export fn check_tool(
	ms, root, script &String, extra &List[String], expect_fail Bool = false
) Void! {
	var env_map = Map[String, String]()
	env_map.add("MS", ms.clone())

	var argv = ["run", f"{root}/{script}"]
	argv.extend(extra.map(a => a.clone()))

	r := exec_cmd(ms, argv, root, env_map)?

	if expect_fail {
		if r.code == 0 {
			return error(Error(f"{script} unexpectedly passed\n{r.stdout}{r.stderr}"))
		}
		return ok()
	}

	if r.code != 0 {
		return error(Error(f"{script} exited with {r.code}\n{r.stdout}{r.stderr}"))
	}
}
