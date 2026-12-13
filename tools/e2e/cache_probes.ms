// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Sub-probes for tools/e2e/cache.ms: generic/node-shift/stdlib-unit/ownership/type
// invalidation.
import (
	GlobOptions, append_file, create_directory, glob from "@std/os/fs.ms",
	compile from "@std/regex.ms",

	file_sha256 from "../lib.ms",
	bin_name, exec_cmd, must_cmd, read_text_file, write_text from "./helpers.ms",
)

export fn init_project(dir, name &String) Void {
	void create_directory(f"{dir}/src", recursive: true).get()
	write_text(
		f"{dir}/ms.toml",
		f"[project]\nname = \"{name}\"\nsource = \"src\"\nentry = \"src/main.ms\"\n"
	)
}

export fn cache_env(
	cache_mode &String, units, cache_dir, opt_off String?
) Map[String, String] {
	var m = Map[String, String]()
	m.add("MS_BUILD_TIMES", "1")
	m.add("MS_CACHE", cache_mode.clone())
	if units != null { m.add("MS_UNITS", units.clone()) }
	if cache_dir != null { m.add("MANUSCRIPT_CACHE_DIR", cache_dir.clone()) }
	if opt_off != null { m.add("MS_OPT_OFF", opt_off.clone()) }
	return m
}

export fn match_re(text, pattern &String) Bool! {
	re := compile(pattern)?
	return ok(re.matches(text))
}

export fn expect_re(text, pattern, label &String) Void! {
	if not match_re(text, pattern)? {
		return error(Error(f"{label}: expected match '{pattern}', got:\n{text}"))
	}
}

export fn expect_no_re(text, pattern, label &String) Void! {
	if match_re(text, pattern)? {
		return error(Error(f"{label}: unexpected match '{pattern}' in:\n{text}"))
	}
}

export fn expect_fail_cmd(
	label, program &String, argv &List[String], cwd &String,
	env_map &Map[String, String]
) Void! {
	r := exec_cmd(program, argv, cwd, env_map)?
	if r.code == 0 {
		return error(Error(f"{label}: expected failure, got 0\n{r.stdout}{r.stderr}"))
	}
}

export fn build_and_expect(
	ms, manifest, out_bin, work &String, env_map &Map[String, String]
) String! {
	void must_cmd(
		out_bin, ms,
		["build", manifest.clone(), "--build-type", "Debug", "-o", out_bin.clone()],
		work, env_map
	)?
	return ok(must_cmd(out_bin, out_bin, [], work, env_map)?.stdout.clone())
}

export fn check_gen_probe(ms, work &String, on_env &Map[String, String]) Void! {
	gen := f"{work}/gen_probe"
	init_project(gen, "gen_probe")

	head := "export interface Same {\n  fn same(other Self) Bool\n}\nexport type Box { value Int }\nfn Box.same(other Box) Bool { return self.value == other.value }\nexport fn make_same(v Int) Same { return Box(value: v) }\n"
	write_text(
		f"{gen}/src/b.ms",
		f"{head}export fn pick[T](x T, n Int) Int \{ return n + 1 \}\n"
	)
	write_text(
		f"{gen}/src/main.ms",
		"import Same, Box, make_same, pick from \"./b.ms\"\nfn main() Void {\n  a := pick(42, 10)\n  b Same := Box(value: 7)\n  ok := b.same(make_same(7))\n  print(f\"{a},{ok}\")\n}\n",
	)
	expect_re(
		build_and_expect(
			ms, f"{gen}/ms.toml", f"{gen}/{bin_name("g1")}", work, on_env
		)?,
		"11,true",
		"gen 1",
	)?
	write_text(
		f"{gen}/src/b.ms",
		f"{head}export fn pick[T](x T, n Int) Int \{ return n + 9 \}\n"
	)
	expect_re(
		build_and_expect(
			ms, f"{gen}/ms.toml", f"{gen}/{bin_name("g2")}", work, on_env
		)?,
		"19,true",
		"gen 2",
	)?
}

export fn check_shift_probe(ms, work &String, on_env &Map[String, String]) Void! {
	shift := f"{work}/shift_probe"
	init_project(shift, "shift_probe")

	tail := "export fn first_label(hold p &Pair) &String {\n  return p.label\n}\nfn move Handle.close() Void! {\n  print(f\"closed:{self.id}\")\n}\n"
	write_text(
		f"{shift}/src/lib.ms",
		f"export type Pair \{ label String \}\nexport type Handle \{ id Int \}\nexport fn bump(n Int) Int \{\n  return n + 1\n\}\n{tail}",
	)
	write_text(
		f"{shift}/src/main.ms",
		"import Pair, Handle, bump, first_label from \"./lib.ms\"\nfn main() Void! {\n  h := Handle(id: 7)\n  p := Pair(label: \"ok\")\n  print(f\"{bump(1)},{first_label(p)},{h.id}\")\n}\n",
	)

	out1 := build_and_expect(
		ms, f"{shift}/ms.toml", f"{shift}/{bin_name("s1")}", work, on_env
	)?
	expect_re(out1, "2,ok", "shift 1")?
	expect_re(out1, "closed:7", "shift 1 close")?
	write_text(
		f"{shift}/src/lib.ms",
		f"export type Pair \{ label String \}\nexport type Handle \{ id Int \}\nexport fn bump(n Int) Int \{\n  var t = n\n  t = t + 1\n  return t + 1\n\}\n{tail}",
	)

	s2 := f"{shift}/{bin_name("s2")}"
	sb2 := must_cmd(
		"shift edit", ms,
		["build", f"{shift}/ms.toml", "--build-type", "Debug", "-o", s2.clone()], work,
		on_env
	)?
	verify_shift_stderr(sb2.stderr)?

	sr2 := must_cmd("shift 2", s2, [], work, on_env)?
	expect_re(sr2.stdout, "3,ok", "shift 2")?
	expect_re(sr2.stdout, "closed:7", "shift 2 close")?
}

fn verify_shift_stderr(stderr &String) Void! {
	expect_re(stderr, "mod cache: 1 hit, 1 miss", "shift mod")?
	expect_re(stderr, "own cache: 1 hit, 1 miss", "shift own")?
	expect_re(stderr, "\ncache: ([2-9]|[1-9][0-9]+) hit, 1 miss", "shift obj")?
	expect_re(stderr, "units: [0-9]+ of [0-9]+ modules, 1 lowered", "shift units")?
}

fn damage_unit_cache(ucache &String) Void! {
	entries := glob(ucache.clone(), GlobOptions(patterns: ["**/*.mslink"])).get_or([])

	for entry in entries {
		full := f"{ucache}/{entry.path}"
		txt := read_text_file(full)?

		if txt.starts_with("ms-unit-calls-v1\n") {
			void append_file(
				full, "main\n1\n@std/string.ms\nno_such_function.0000000000000000\n"
			).wait()?
		} else if match_re(txt, "^ms-unit-needs-v1\n[1-9]")? {
			lines := txt.split("\n")

			if lines.length() >= 3 {
				kept := lines.take(lines.length() - 3)
				write_text(full, f"{kept.join("\n")}\n")
			}
		}
	}
}

type UnitCtx {
	ms, work, uwork, ucache, one_bin, u1_a String
}

export fn check_unit_probe(ms, work &String) Void! {
	ucache := f"{work}/unit-cache"
	uwork := f"{work}/unit_probe"
	void create_directory(f"{uwork}/fresh", recursive: true).get()

	u_env := cache_env("on", cache_dir: ucache.clone())
	u_verify := cache_env("verify", cache_dir: ucache.clone())
	u1_a := "import (\n\texists from \"@std/os/fs.ms\",\n)\n\nfn main() Void {\n\tmissing := exists(\"no-such-file\").is_error()\n\tprint(f\"{missing},{\" a \".trim()}\")\n}\n"
	write_text(f"{uwork}/one.ms", u1_a)
	write_text(
		f"{uwork}/two.ms",
		"fn main() Void {\n\tparts := \"a,b,c\".split(\",\")\n\tprint(f\"{parts.length()},{\"Ab\".upper()}\")\n}\n",
	)

	one_bin := f"{uwork}/{bin_name("one")}"
	void must_cmd(
		"unit one cold", ms,
		["build", f"{uwork}/one.ms", "--build-type", "Debug", "-o", one_bin.clone()],
		work, u_env
	)?
	write_text(f"{uwork}/one.ms", u1_a.replace("\" a \"", "\" b \""))

	ue := must_cmd(
		"unit one edit", ms,
		["build", f"{uwork}/one.ms", "--build-type", "Debug", "-o", one_bin.clone()],
		work, u_env
	)?
	expect_re(
		ue.stderr, "units: [0-9]+ of [0-9]+ modules, 1 lowered", "unit edit units"
	)?
	expect_re(ue.stderr, "\ncache: [1-9][0-9]* hit, 1 miss", "unit edit cache")?
	expect_re(
		must_cmd("unit one run", one_bin, [], work, u_env)?.stdout, "false,b",
		"unit one"
	)?

	ctx := UnitCtx(
		ms: ms.clone(), work: work.clone(), uwork: uwork, ucache: ucache,
		one_bin: one_bin, u1_a: u1_a
	)
	check_unit_verify_and_damage(ctx, u_env, u_verify)?
}

fn check_unit_verify_and_damage(
	ctx &UnitCtx, u_env, u_verify &Map[String, String]
) Void! {
	expect_re(
		build_and_expect(
			ctx.ms, f"{ctx.uwork}/two.ms", f"{ctx.uwork}/{bin_name("two")}", ctx.work,
			u_env
		)?,
		"3,AB",
		"unit two",
	)?

	fresh_one := f"{ctx.uwork}/fresh/{bin_name("one")}"
	void must_cmd(
		"unit one verify",
		ctx.ms,
		[
			"build", f"{ctx.uwork}/one.ms", "--build-type", "Debug", "-o",
			fresh_one.clone()
		],
		ctx.work,
		u_verify,
	)?
	void must_cmd(
		"unit two verify",
		ctx.ms,
		[
			"build", f"{ctx.uwork}/two.ms", "--build-type", "Debug", "-o",
			f"{ctx.uwork}/fresh/{bin_name("two")}"
		],
		ctx.work,
		u_verify,
	)?
	if file_sha256(ctx.one_bin) != file_sha256(fresh_one) {
		return error(
			Error(
				"cached unit build and fresh build produced different binaries"
			)
		)
	}

	check_unit_damage(ctx, u_env)?
}

fn check_unit_damage(ctx &UnitCtx, u_env &Map[String, String]) Void! {
	damage_unit_cache(ctx.ucache)?
	write_text(f"{ctx.uwork}/one.ms", ctx.u1_a.replace("\" a \"", "\" c \""))
	expect_re(
		build_and_expect(
			ctx.ms, f"{ctx.uwork}/one.ms", f"{ctx.uwork}/{bin_name("one_d")}", ctx.work,
			u_env
		)?,
		"false,c",
		"unit damaged",
	)?
	expect_re(
		build_and_expect(
			ctx.ms, f"{ctx.uwork}/one.ms", f"{ctx.uwork}/{bin_name("one_h")}", ctx.work,
			u_env
		)?,
		"false,c",
		"unit healed",
	)?
}

type EditProbe {
	dir, name, init_b, main_src, edit_b String
	expect_own_hit Bool
}

fn check_edit_breaks_types(
	ms &String, p &EditProbe, on_env &Map[String, String]
) Void! {
	init_project(p.dir, p.name)
	write_text(f"{p.dir}/src/b.ms", p.init_b)
	write_text(f"{p.dir}/src/main.ms", p.main_src)
	void must_cmd(
		f"{p.name} cold", ms, ["check", "--only", "types", f"{p.dir}/ms.toml"], p.dir,
		on_env
	)?

	warm := must_cmd(
		f"{p.name} warm", ms, ["check", "--only", "types", f"{p.dir}/ms.toml"], p.dir,
		on_env
	)?
	if p.expect_own_hit {
		expect_re(warm.stderr, "own cache: 2 hit, 0 miss", f"{p.name} warm")?
	}
	write_text(f"{p.dir}/src/b.ms", p.edit_b)
	expect_fail_cmd(
		p.name, ms, ["check", "--only", "types", f"{p.dir}/ms.toml"], p.dir, on_env
	)?
}

export fn check_invalidation_probes(
	ms, work &String, on_env &Map[String, String]
) Void! {
	own_main := "import use_list from \"./b.ms\"\nfn main() Void {\n  xs := [1, 2, 3]\n  a := use_list(xs)\n  b := xs.length()\n  print(f\"{a + b}\")\n}\n"
	own_ok := "export fn use_list(xs &List[Int]) UInt {\n  return xs.length()\n}\n"
	probes := [
		EditProbe(
			dir: f"{work}/const_probe",
			name: "const_probe",
			init_b: "PRIV := 1\nexport X := PRIV\n",
			main_src: "import X from \"./b.ms\"\nfn f() Int { return X }\nfn main() Void { print(f\"{f()}\") }\n",
			edit_b: "PRIV := \"s\"\nexport X := PRIV\n",
			expect_own_hit: false,
		),
		EditProbe(
			dir: f"{work}/own_body",
			name: "own_body",
			init_b: own_ok.clone(),
			main_src: own_main.clone(),
			edit_b: "export fn use_list(xs &List[Int]) UInt {\n  bag := [xs]\n  return bag.length()\n}\n",
			expect_own_hit: true,
		),
		EditProbe(
			dir: f"{work}/own_sig",
			name: "own_sig",
			init_b: own_ok,
			main_src: own_main,
			edit_b: "export fn use_list(xs List[Int]) UInt {\n  return xs.length()\n}\n",
			expect_own_hit: true,
		),
		EditProbe(
			dir: f"{work}/ref_probe",
			name: "ref_probe",
			init_b: "export fn first(hold xs &List[Error]) Error! {\n  if xs.length() == 0 { return error(Error(\"empty\")) }\n  return ok(xs[0].clone())\n}\n",
			main_src: "import first from \"./b.ms\"\nfn pick(failures List[Error]) String! {\n  failure := first(failures)?\n  return ok(failure.message.clone())\n}\nfn main() Void {\n  print(pick([Error(\"a\")]).get_or(\"none\"))\n}\n",
			edit_b: "export fn first(hold xs &List[Error]) &Error! {\n  if xs.length() == 0 { return error(Error(\"empty\")) }\n  return ok(xs[0])\n}\n",
			expect_own_hit: false,
		),
		EditProbe(
			dir: f"{work}/field_probe",
			name: "field_probe",
			init_b: "export type Cursor {\n  items &List[String]\n  at Int\n}\n",
			main_src: "import Cursor from \"./b.ms\"\nfn main() Void {\n  names := [\"a\"]\n  c := Cursor(names, 0)\n  print(f\"{c.items.length()}\")\n  print(f\"{names.length()}\")\n}\n",
			edit_b: "export type Cursor {\n  items List[String]\n  at Int\n}\n",
			expect_own_hit: false,
		),
	]
	for p in probes { check_edit_breaks_types(ms, p, on_env)? }
	check_gate_probe(ms, work, on_env)?
}

fn check_gate_probe(ms, work &String, on_env &Map[String, String]) Void! {
	gp := f"{work}/gate_probe"
	init_project(gp, "gate_probe")
	write_text(
		f"{gp}/src/a.ms",
		"type Counter {\n  n Int\n}\nfn var Counter.inc() Int {\n  self.n = self.n + 1\n  return self.n\n}\nexport fn bad() fn() Int {\n  var c = Counter(0)\n  return c.inc\n}\n",
	)
	write_text(
		f"{gp}/src/b.ms",
		"export fn relay(v &Int!) Int! {\n  x := v?\n  return ok(x)\n}\n"
	)
	write_text(
		f"{gp}/src/main.ms",
		"import bad from \"./a.ms\"\nimport relay from \"./b.ms\"\nfn main() Void {\n  f := bad()\n  print(f\"{f()}\")\n  print(f\"{relay(ok(1)).get_or(0)}\")\n}\n",
	)
	expect_fail_cmd(
		"escaping method", ms, ["check", "--only", "types", f"{gp}/ms.toml"], gp, on_env
	)?
	write_text(f"{gp}/src/a.ms", "export fn bad() fn() Int {\n  return () => 1\n}\n")
	expect_fail_cmd(
		"hidden finding", ms, ["check", "--only", "types", f"{gp}/ms.toml"], gp, on_env
	)?
}
