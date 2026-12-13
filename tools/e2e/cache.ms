// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// End-to-end check of the per-file `.o`/`.msmod`/`.mslink` build caches and `ms clean`
// across Debug (Cranelift) and Release (LLVM).
import (
	GlobOptions, append_file, exists, glob, remove from "@std/os/fs.ms",
	compile from "@std/regex.ms",

	cache_env, check_gen_probe, check_invalidation_probes, check_shift_probe,
	check_unit_probe, expect_fail_cmd, expect_no_re, expect_re, init_project,
	match_re from "./cache_probes.ms",
	bin_name, clean_dir, exec_cmd, must_cmd, read_text_file,
	write_text from "./helpers.ms",
)

fn check_fault_trace(label, binary, work &String, env_map &Map[String, String]) Void! {
	r := exec_cmd(binary, ["boom"], work, env_map)?
	if r.code == 0 {
		return error(Error(f"{label}: expected fault exit status, got 0"))
	}

	combined := f"{r.stdout}{r.stderr}"
	if (
		not match_re(combined, "src[/\\\\]b\\.ms:")?
		or not combined.contains("in explode") or not combined.contains("in main")
	) {
		return error(Error(
			f"{label}: expected multi-CGU fault trace naming src/b.ms, explode, main; got:\n{combined}"
		))
	}
}

fn write_b_ms(work, literal &String, base_val Int) Void {
	write_text(
		f"{work}/src/b.ms",
		f"export fn extra_b(k Int) String \{\n  if k <= 0 \{ return \"{literal}\" \}\n  return extra_b(k - 1)\n\}\n\nexport fn compute_b(n Int) Int \{\n  if n <= 0 \{\n    s := extra_b(1)\n    return {base_val} + ((s.length() - s.length()).to_int() or 0)\n  \}\n  return compute_b(n - 1) + n * 2\n\}\n\nexport fn explode(x Int) Int \{\n  if x < 0 \{ return explode(x + 1) \}\n  xs := [1, 2, 3]\n  return xs[x]\n\}\n",
	)
}

fn check_debug_cold(ms, work, manifest &String, on_env &Map[String, String]) Void! {
	r := must_cmd(
		"debug cold",
		ms,
		[
			"build", manifest.clone(), "--build-type", "Debug", "-o",
			f"{work}/{bin_name("dbg1")}"
		],
		work,
		on_env,
	)?
	expect_re(r.stderr, "cache: 0 hit, ([2-9]|[1-9][0-9]+) miss", "debug cold")?
	expect_re(r.stderr, "mod cache: 0 hit, 4 miss", "debug cold mod")?
	if not exists(f"{work}/.ms-cache").get_or(false) {
		return error(Error("expected .ms-cache after cold build"))
	}
}

fn check_debug_warm(ms, work, manifest &String, on_env &Map[String, String]) Void! {
	dbg2 := f"{work}/{bin_name("dbg2")}"
	rw := must_cmd(
		"debug warm", ms,
		["build", manifest.clone(), "--build-type", "Debug", "-o", dbg2.clone()], work,
		on_env
	)?
	expect_re(rw.stderr, "link cache: hit \\(([2-9]|[1-9][0-9]+) objs\\)", "debug warm")?
	expect_no_re(rw.stderr, "ms build:   check|ms build: codegen", "debug warm")?
	expect_re(
		must_cmd("debug run", dbg2, [], work, on_env)?.stdout, "55,37,56", "debug run"
	)?
	check_fault_trace("debug fault trace", dbg2, work, on_env)?
}

fn check_debug_stamp(ms, work, manifest &String, on_env &Map[String, String]) Void! {
	dbg2 := f"{work}/{bin_name("dbg2")}"
	rmr := must_cmd(
		"ms run warm", ms, ["run", manifest.clone(), "--build-type", "Debug"], work,
		on_env
	)?
	expect_re(
		rmr.stderr, "link cache: hit \\(([2-9]|[1-9][0-9]+) objs\\)", "ms run warm"
	)?
	expect_re(rmr.stdout, "55,37,56", "ms run warm")?

	rst := must_cmd(
		"stamp hit", ms,
		["build", manifest.clone(), "--build-type", "Debug", "-o", dbg2.clone()], work,
		on_env
	)?
	expect_re(rst.stderr, "link cache: hit \\(output up to date\\)", "output stamp")?
	expect_no_re(rst.stderr, "ms build:   lld", "output stamp")?
}

fn check_debug_tamper_and_opt(
	ms, work, manifest &String, on_env &Map[String, String]
) Void! {
	dbg2 := f"{work}/{bin_name("dbg2")}"
	write_text(dbg2, "tampered")

	rt := must_cmd(
		"tamper relink", ms,
		["build", manifest.clone(), "--build-type", "Debug", "-o", dbg2.clone()], work,
		on_env
	)?
	expect_re(
		rt.stderr, "link cache: hit \\(([2-9]|[1-9][0-9]+) objs\\)", "tamper relink"
	)?
	expect_re(
		must_cmd("repaired run", dbg2, [], work, on_env)?.stdout, "55,37,56",
		"repaired run"
	)?

	opt_env := cache_env("on", opt_off: "const_fold")
	ropt := must_cmd(
		"MS_OPT_OFF",
		ms,
		[
			"build", manifest.clone(), "--build-type", "Debug", "-o",
			f"{work}/{bin_name("dbg_opt_off")}"
		],
		work,
		opt_env,
	)?
	expect_no_re(ropt.stderr, "link cache: hit", "MS_OPT_OFF")?
}

fn check_debug_ms_test(ms, work, manifest &String, on_env &Map[String, String]) Void! {
	write_text(
		f"{work}/src/a_test.ms",
		"import compute_a from \"./a.ms\"\nimport expect_equal from \"@std/test/test.ms\"\ntest \"compute_a works\" {\n  expect_equal(compute_a(10), 55)?\n}\n",
	)
	expect_re(
		must_cmd("ms test cold", ms, ["test", manifest.clone()], work, on_env)?.stdout,
		"1 tests, 0 failed", "ms test cold"
	)?

	rtw := must_cmd("ms test warm", ms, ["test", manifest.clone()], work, on_env)?
	expect_re(rtw.stderr, "link cache: hit \\([1-9][0-9]* objs\\)", "ms test warm")?
	expect_no_re(rtw.stderr, "ms build:   check|ms build: codegen", "ms test warm")?
	expect_re(
		must_cmd(
			"ms test list", ms, ["test", manifest.clone(), "--list"], work, on_env
		)?.stdout,
		"src/a_test\\.ms::compute_a works",
		"ms test list",
	)?
	void remove(f"{work}/src/a_test.ms").get()
}

fn check_debug_corrupt_mslink(
	ms, work, manifest &String, on_env &Map[String, String]
) Void! {
	link_files := glob(f"{work}/.ms-cache", GlobOptions(patterns: ["**/*.mslink"])).get_or(
		[]
	)
	if link_files.is_empty() {
		return error(Error("expected .mslink files under .ms-cache"))
	}

	for lf in link_files {
		write_text(f"{work}/.ms-cache/{lf.path}", "CORRUPT_MSLINK_BYTES")
	}

	rc := must_cmd(
		"corrupt mslink",
		ms,
		[
			"build", manifest.clone(), "--build-type", "Debug", "-o",
			f"{work}/{bin_name("dbg2b")}"
		],
		work,
		on_env,
	)?
	expect_re(rc.stderr, "cache: ([2-9]|[1-9][0-9]+) hit, 0 miss", "corrupt mslink")?
	expect_re(rc.stderr, "mod cache: 4 hit, 0 miss", "corrupt mslink mod")?

	rh := must_cmd(
		"healed mslink",
		ms,
		[
			"build", manifest.clone(), "--build-type", "Debug", "-o",
			f"{work}/{bin_name("dbg2c")}"
		],
		work,
		on_env,
	)?
	expect_re(
		rh.stderr, "link cache: hit \\(([2-9]|[1-9][0-9]+) objs\\)", "healed mslink"
	)?
}

fn check_debug_edit_and_verify(
	ms, work, manifest &String, on_env, verify_env &Map[String, String]
) Void! {
	write_b_ms(work, "edited long string literal in b.ms shifting data ids", 8)

	dbg3 := f"{work}/{bin_name("dbg3")}"
	re1 := must_cmd(
		"debug 1-file edit", ms,
		["build", manifest.clone(), "--build-type", "Debug", "-o", dbg3.clone()], work,
		on_env
	)?
	expect_re(re1.stderr, "\ncache: ([4-9]|[1-9][0-9]+) hit, 1 miss", "1-file edit")?
	expect_re(
		re1.stderr, "units: [0-9]+ of [0-9]+ modules, 1 lowered", "1-file edit units"
	)?
	expect_re(re1.stderr, "mod cache: 3 hit, 1 miss", "1-file edit mod")?
	expect_re(
		must_cmd("edited run", dbg3, [], work, on_env)?.stdout, "55,38,56", "edited run"
	)?
	void must_cmd(
		"debug verify",
		ms,
		[
			"build", manifest.clone(), "--build-type", "Debug", "-o",
			f"{work}/{bin_name("dbg4")}"
		],
		work,
		verify_env,
	)?
}

fn delete_one_cached_obj(work &String) Void! {
	hex_re := compile("[0-9a-f]{32}")?

	for lf in glob(f"{work}/.ms-cache", GlobOptions(patterns: ["**/*.mslink"])).get_or(
		[]
	) {
		ldata := read_text_file(f"{work}/.ms-cache/{lf.path}")?
		found := hex_re.capture(ldata)

		if not found.is_empty() {
			key := found[0]
			for mo in glob(f"{work}/.ms-cache", GlobOptions(patterns: [f"**/{key}.o"])).get_or(
				[]
			) {
				void remove(f"{work}/.ms-cache/{mo.path}").get()
			}
		}
	}
}

fn check_release_cold_warm(
	ms, work, manifest &String, rel_env &Map[String, String]
) Void! {
	rel2 := f"{work}/{bin_name("rel2")}"
	expect_re(
		must_cmd(
			"release cold",
			ms,
			[
				"build", manifest.clone(), "--build-type", "Release", "-o",
				f"{work}/{bin_name("rel1")}"
			],
			work,
			rel_env,
		)?.stderr,
		"cache: 0 hit, ([2-9]|[1-9][0-9]+) miss",
		"release cold",
	)?
	expect_re(
		must_cmd(
			"release warm", ms,
			["build", manifest.clone(), "--build-type", "Release", "-o", rel2.clone()],
			work, rel_env
		)?.stderr,
		"link cache: hit \\(([2-9]|[1-9][0-9]+) objs\\)",
		"release warm",
	)?
	expect_re(
		must_cmd("release run", rel2, [], work, rel_env)?.stdout, "55,38,56",
		"release run"
	)?
	check_fault_trace("release fault trace", rel2, work, rel_env)?
}

fn check_release_edits(
	ms, work, manifest &String, rel_env, rel_verify &Map[String, String]
) Void! {
	delete_one_cached_obj(work)?

	rmo := must_cmd(
		"release missing obj",
		ms,
		[
			"build", manifest.clone(), "--build-type", "Release", "-o",
			f"{work}/{bin_name("rel2b")}"
		],
		work,
		rel_env,
	)?
	expect_no_re(rmo.stderr, "link cache: hit", "release missing obj")?
	expect_re(
		rmo.stderr, "cache: ([2-9]|[1-9][0-9]+) hit, 1 miss", "release missing obj"
	)?
	check_release_edit_and_range(ms, work, manifest, rel_env, rel_verify)?
}

fn check_release_edit_and_range(
	ms, work, manifest &String, rel_env, rel_verify &Map[String, String]
) Void! {
	rel3 := f"{work}/{bin_name("rel3")}"
	write_b_ms(work, "second edited long string literal in b.ms for release check", 9)
	expect_re(
		must_cmd(
			"release edit", ms,
			["build", manifest.clone(), "--build-type", "Release", "-o", rel3.clone()],
			work, rel_env
		)?.stderr,
		"cache: [3-9][0-9]* hit, [1-9][0-9]* miss",
		"release edit",
	)?
	expect_re(
		must_cmd("release edited run", rel3, [], work, rel_env)?.stdout, "55,39,56",
		"release edited run"
	)?

	main_txt := read_text_file(f"{work}/src/main.ms")?.replace(
		"compute_b(5)", "compute_b(7)"
	)
	write_text(f"{work}/src/main.ms", main_txt)
	expect_re(
		must_cmd(
			"caller edit",
			ms,
			[
				"build", manifest.clone(), "--build-type", "Release", "-o",
				f"{work}/{bin_name("rel5")}"
			],
			work,
			rel_env,
		)?.stderr,
		"cache: [0-9]+ hit, 1 miss",
		"caller edit",
	)?
	void must_cmd(
		"release verify",
		ms,
		[
			"build", manifest.clone(), "--build-type", "Release", "-o",
			f"{work}/{bin_name("rel4")}"
		],
		work,
		rel_verify,
	)?
}

fn check_corrupt_msmod(ms, work, manifest &String, on_env &Map[String, String]) Void! {
	mod_files := glob(f"{work}/.ms-cache", GlobOptions(patterns: ["**/*.msmod"])).get_or(
		[]
	)
	if mod_files.is_empty() {
		return error(Error("expected .msmod files under .ms-cache"))
	}

	for mf in mod_files {
		write_text(f"{work}/.ms-cache/{mf.path}", "CORRUPT_MSMD_BYTES")
	}

	rcm := must_cmd(
		"corrupt msmod", ms, ["check", "--only", "types", manifest.clone()], work,
		on_env
	)?
	expect_re(rcm.stderr, "mod cache: 0 hit, 4 miss", "corrupt msmod")?
	expect_re(rcm.stderr, "own cache: 0 hit, 4 miss", "corrupt msmod own")?

	rhm := must_cmd(
		"healed msmod", ms, ["check", "--only", "types", manifest.clone()], work, on_env
	)?
	expect_re(rhm.stderr, "mod cache: 4 hit, 0 miss", "healed msmod")?
	expect_re(rhm.stderr, "own cache: 4 hit, 0 miss", "healed msmod own")?
}

fn check_api_and_private_edits(
	ms, work, manifest &String, on_env, verify_env &Map[String, String]
) Void! {
	for variant in [
		"sig|Int|fn step() Void", "const|Int32|fn step() Void",
		"iface|Int32|var fn step() Void"
	] {
		parts := variant.split("|")
		write_text(
			f"{work}/src/c.ms",
			f"export BONUS {parts[1]} := 1\n\nexport interface Stepper \{\n  {parts[2]}\n\}\n\nexport fn compute_c(n Int, bonus Int = 0) Int \{\n  if n <= 0 \{ return 11 + bonus \}\n  return compute_c(n - 1, bonus: bonus) + n * 3\n\}\n",
		)
		expect_re(
			must_cmd(
				f"c.ms {parts[0]}", ms, ["check", "--only", "types", manifest.clone()],
				work, on_env
			)?.stderr,
			"mod cache: 2 hit, 2 miss",
			f"c.ms {parts[0]}",
		)?
	}

	void append_file(f"{work}/src/c.ms", "\nfn private_probe() Int {\n  return 1\n}\n").wait().get()

	rpriv := must_cmd(
		"private fn", ms, ["check", "--only", "types", manifest.clone()], work, on_env
	)?
	expect_re(rpriv.stderr, "mod cache: 3 hit, 1 miss", "private fn mod")?
	expect_re(rpriv.stderr, "own cache: 3 hit, 1 miss", "private fn own")?
	check_invalidation_probes(ms, work, on_env)?
	void must_cmd(
		"mod own verify", ms, ["check", "--only", "types", manifest.clone()], work,
		verify_env
	)?
	write_text(
		f"{work}/src/c.ms",
		"export fn compute_c(n Int) Int {\n  if n <= 0 { return 11 }\n  return compute_c(n - 1) + n * 3\n}\n",
	)
}

fn check_clean(ms, work, manifest &String, on_env &Map[String, String]) Void! {
	off_env := cache_env("off")
	expect_no_re(
		must_cmd(
			"cache off",
			ms,
			[
				"build", manifest.clone(), "--build-type", "Debug", "-o",
				f"{work}/{bin_name("off")}"
			],
			work,
			off_env,
		)?.stderr,
		"cache:",
		"cache off",
	)?
	expect_fail_cmd(
		"clean nonexistent", ms, ["clean", f"{work}/no-such-project"], work, on_env
	)?
	if not exists(f"{work}/.ms-cache").get_or(false) {
		return error(Error("ms clean on nonexistent deleted .ms-cache"))
	}

	cl1 := must_cmd("clean first", ms, ["clean", manifest.clone()], work, on_env)?
	if exists(f"{work}/.ms-cache").get_or(false) {
		return error(Error("ms clean did not remove .ms-cache"))
	}

	expect_re(cl1.stdout, "Cleaned ", "clean first")?
	expect_re(
		must_cmd(
			"clean second", ms, ["clean", manifest.clone()], work, on_env
		)?.stdout,
		"Cache already clean",
		"clean second",
	)?
}

fn check_override_dir(ms, work, manifest &String) Void! {
	shared := f"{work}/shared-ci-cache"
	sh_env := cache_env("on", cache_dir: shared.clone())
	void must_cmd(
		"override cold",
		ms,
		[
			"build", manifest.clone(), "--build-type", "Debug", "-o",
			f"{work}/{bin_name("ov1")}"
		],
		work,
		sh_env,
	)?
	if exists(f"{work}/.ms-cache").get_or(false) or not exists(shared).get_or(false) {
		return error(Error("MANUSCRIPT_CACHE_DIR did not redirect cache"))
	}

	expect_re(
		must_cmd(
			"override warm",
			ms,
			[
				"build", manifest.clone(), "--build-type", "Debug", "-o",
				f"{work}/{bin_name("ov2")}"
			],
			work,
			sh_env,
		)?.stderr,
		"link cache: hit \\(([2-9]|[1-9][0-9]+) objs\\)",
		"override warm",
	)?
	void must_cmd("override clean", ms, ["clean", manifest.clone()], work, sh_env)?
	if exists(shared).get_or(false) {
		return error(Error("ms clean did not remove MANUSCRIPT_CACHE_DIR"))
	}
}

fn check_debug_suite(
	ms, work, manifest &String, on_env, verify_env &Map[String, String]
) Void! {
	check_debug_cold(ms, work, manifest, on_env)?
	check_debug_warm(ms, work, manifest, on_env)?
	check_debug_stamp(ms, work, manifest, on_env)?
	check_debug_tamper_and_opt(ms, work, manifest, on_env)?
	check_debug_ms_test(ms, work, manifest, on_env)?
	check_debug_corrupt_mslink(ms, work, manifest, on_env)?
	check_debug_edit_and_verify(ms, work, manifest, on_env, verify_env)?
}

fn check_clean_suite(ms, work, manifest &String, on_env &Map[String, String]) Void! {
	check_clean(ms, work, manifest, on_env)?
	check_override_dir(ms, work, manifest)?
}

export fn check_cache(ms, work &String) Void! {
	clean_dir(work)
	init_project(work, "cache_probe")
	write_text(
		f"{work}/src/a.ms",
		"export fn compute_a(n Int) Int {\n  if n <= 1 { return n }\n  return compute_a(n - 1) + compute_a(n - 2)\n}\n",
	)
	write_b_ms(work, "initial long string literal in b.ms for cache test", 7)
	write_text(
		f"{work}/src/c.ms",
		"export fn compute_c(n Int) Int {\n  if n <= 0 { return 11 }\n  return compute_c(n - 1) + n * 3\n}\n",
	)
	write_text(
		f"{work}/src/main.ms",
		"import compute_a from \"./a.ms\"\nimport compute_b, explode from \"./b.ms\"\nimport compute_c from \"./c.ms\"\nimport args from \"@std/os/process.ms\"\n\nfn main() Void {\n  a := compute_a(10)\n  b := compute_b(5)\n  c := compute_c(5)\n  if args().length() > 0 {\n    print(f\"{explode(99)}\")\n  }\n  print(f\"{a},{b},{c}\")\n}\n",
	)

	on_env := cache_env("on")
	verify_env := cache_env("verify")
	rel_env := cache_env("on", units: "2")
	rel_verify := cache_env("verify", units: "2")
	manifest := f"{work}/ms.toml"
	check_debug_suite(ms, work, manifest, on_env, verify_env)?
	check_gen_probe(ms, work, on_env)?
	check_shift_probe(ms, work, on_env)?
	check_unit_probe(ms, work)?
	check_release_cold_warm(ms, work, manifest, rel_env)?
	check_release_edits(ms, work, manifest, rel_env, rel_verify)?
	check_corrupt_msmod(ms, work, manifest, on_env)?
	check_api_and_private_edits(ms, work, manifest, on_env, verify_env)?
	check_clean_suite(ms, work, manifest, on_env)?
}
