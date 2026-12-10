// ms: allow_effect std.console.write
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run

// Ownership fuzz (`make ownership-fuzz`): writes random programs that mix moves,
// borrows, closures, returned parts and temporaries over strings, lists and nested
// records, then runs every program the checker accepts in Debug (Cranelift) and Release
// (LLVM) and fails on a crash, a wrong printed line, output that differs between the
// builds, or (with the counting runtime that tools/leak-check.ms also builds) a block
// left live at exit. Every value is a long text of the form
// `<prefix><number>-<letters>`, so any printed line that does not match that shape, or
// a bare number, is a borrow that read freed or reused storage. The checker rejects
// most programs (use after move, a borrow held over a change); only the rest run.
// Arguments: seed (default 1) and count (default 200). MS names the ms that runs the
// programs (default .artifacts/build/ci/src/cli/ms). Usage: ms run
// tools/ownership-fuzz.ms [-- seed count]
import (
	arguments, working_directory from "@std/os/env.ms",
	temporary, write_file from "@std/os/fs.ms",
	CommandOutput, run from "@std/os/process.ms",
	SeededRandom, seeded from "@std/random.ms",

	tool_ms, use_stats_runtime from "./lib.ms",
)

HEADER := """
type P {
	name String
	tags List[String]
}

type W {
	p P
	o String?
}

fn eat(move s String) Int {
	return s.length()
}

fn peek(s String) Int {
	return s.length()
}

fn pick(hold a String, b String) &String {
	return a
}

fn part(hold p P) &String {
	return p.name
}

fn tag0(hold p P) &String {
	return p.tags[0]
}

fn first_of(hold xs List[String]) &String? {
	return xs.first()
}

fn grow(var xs List[String], move s String) Void {
	xs.append(s)
}

fn rename(var p P, move s String) Void {
	p.name = s
}

fn mkp(move s String) P {
	t := s.clone()
	return P(s, [t])
}

fn wrap(move p P) W {
	return W(p, null)
}

fn upd(var w W, move s String) Void {
	w.o = s
}

fn mkw(n Int) W {
	return W(P(f"wn{n}-ffffffffffffffffffffffffffffff", [f"wt{n}-gggggggggggggggggggggggggg"]), f"wo{n}-hhhhhhhhhhhhhhhhhhhhhhhhhhhh")
}

fn mkl(n Int) List[String] {
	return [f"e{n}-cccccccccccccccccccccccccccccc", f"e{n}-cccccccccccccccccccccccccccccd"]
}

fn ret_cl(s String) fn() Int {
	own := s.clone()
	return () => own.length()
}

interface Show {
	fn show() String
}

fn P.show() String {
	return self.name.clone()
}

fn call_len(f fn() Int) Int {
	return f()
}

fn call_pop(f fn() String?, xs List[String]) Int {
	void f()
	return xs.length()
}

fn run_cb(f fn() Void) Void {
	f()
}

"""
// Expressions that read a part of a temporary; `K` stands for a fresh number.
TEMPORARIES := [
	"mkw(K).p.name", "mkw(K).p.tags[0]", "mkw(K).o.get()",
	"part(mkp(f\"q{K}-jjjjjjjjjjjjjjjjjjjjjjjjjjjjjj\"))", "mkl(K)[0]",
	"mkl(K).first().get()", "part(mkw(K).p)", "pick(mkl(K)[0], mkl(K)[1])",
	"wrap(mkp(f\"q{K}-jjjjjjjjjjjjjjjjjjjjjjjjjjjjjj\")).p.name",
	"mkp(f\"q{K}-jjjjjjjjjjjjjjjjjjjjjjjjjjjjjj\").tags.first().get()"
]

// The names in scope, by kind, and the owned ones already moved away.
type Gen {
	rng SeededRandom
	lines List[String]
	strings List[String]
	lists List[String]
	records List[String]
	wrappers List[String]
	optionals List[String]
	dead List[String]
	serial Int
}

// Adds one statement.
fn var Gen.emit(line String) Void {
	self.lines.append(line)
}

fn var Gen.fresh(prefix &String) String {
	self.serial += 1
	return f"{prefix}{self.serial}"
}

// The names of one kind: 0 strings, 1 lists, 2 records, 3 wrappers, 4 optionals.
fn Gen.names(kind Int) List[String] {
	if kind == 0 { return self.strings.clone() }
	if kind == 1 { return self.lists.clone() }
	if kind == 2 { return self.records.clone() }
	if kind == 3 { return self.wrappers.clone() }

	return self.optionals.clone()
}

// A random index into `count` entries.
fn var Gen.index(count UInt) UInt {
	return self.rng.int(0, count.to_int() or 0).to_uint64() or 0
}

// A random name of a kind, or "" when there is none. A moved name is skipped.
fn var Gen.any(kind Int) String {
	live := self.names(kind).filter(n => not self.dead.contains(n)).map(n => n.clone())
	if live.is_empty() { return "" }

	return live[self.index(live.length())].clone()
}

// A string to move: an owned name that dies here, else a copy of a borrowed one.
fn var Gen.moved() String {
	owned := self.strings.filter(
		n => (not self.dead.contains(n) and not n.starts_with("b"))
	).map(n => n.clone())

	if owned.is_empty() {
		borrowed := self.any(0)
		if borrowed == "" { return self.text("str", "a") }

		return f"{borrowed}.clone()"
	}

	name := owned[self.index(owned.length())].clone()
	self.dead.append(name.clone())
	return name
}

fn var Gen.text(prefix, letters &String) String {
	self.serial += 1
	return f"f\"{prefix}\{{self.serial}\}-{letters.repeat(30)}\""
}

// The names `step` found in scope, by kind (empty when there is none).
type Names {
	s, l, p, w, o String
}

// Whether `ok` holds and the name exists.
fn when(ok Bool, name &String) Bool {
	return ok and name != ""
}

// Statements picked by numbers 0..6 of the chain: true when one was added.
fn var Gen.declare(pick Int, n &Names) Bool {
	s := n.s.clone()
	p := n.p.clone()

	if pick < 3 {
		v := self.fresh("s")
		h1 := self.text("str", "a")
		self.emit(f"{v} := {h1}")
		self.strings.append(v)
		return true
	}

	if pick < 5 {
		v := self.fresh("sv")
		h1 := self.text("str", "b")
		self.emit(f"var {v} = {h1}")
		self.strings.append(v)
		return true
	}

	if pick < 7 {
		v := self.fresh("l")
		h1 := self.text("e", "c")
		self.emit(f"var {v} List[String] = [{h1}]")
		self.lists.append(v)
		return true
	}

	if pick < 9 {
		v := self.fresh("p")
		h1 := self.text("n", "d")
		h2 := self.text("t", "e")
		self.emit(f"var {v} = P({h1}, [{h2}])")
		self.records.append(v)
		return true
	}

	if pick < 10 {
		v := self.fresh("w")
		self.emit(f"var {v} = mkw({self.serial})")
		self.wrappers.append(v)
		return true
	}

	if when(pick < 12, s) {
		v := self.fresh("b")
		self.emit(f"{v} := {s}")
		self.strings.append(v)
		return true
	}

	if when(pick < 14, p) {
		v := self.fresh("b")
		self.emit(f"{v} := {p}.{["name", "tags[0]"][self.rng.int(0, 2)]}")
		self.strings.append(v)
		return true
	}

	return false
}

// Statements picked by numbers 7..13 of the chain: true when one was added.
fn var Gen.borrow(pick Int, n &Names) Bool {
	s := n.s.clone()
	l := n.l.clone()
	w := n.w.clone()

	if when(pick < 15, l) {
		v := self.fresh("b")
		self.emit(f"{v} := {l}[0]")
		self.strings.append(v)
		return true
	}

	if when(pick < 16, w) {
		v := self.fresh("b")
		self.emit(f"{v} := {w}.p.name")
		self.strings.append(v)
		return true
	}

	if when(pick < 18, l) {
		h1 := self.moved()
		self.emit(f"{l}.append({h1})")
		return true
	}

	if when(when(pick < 19, l), s) {
		self.emit(f"{l}.append({s}.clone())")
		return true
	}

	if pick < 20 {
		h1 := self.moved()
		self.emit(f"print(f\"\{eat({h1})\}\")")
		return true
	}

	if when(pick < 21, s) {
		self.emit(f"print(f\"\{peek({s})\}\")")
		return true
	}

	if when(pick < 22, s) {
		v := self.fresh("b")
		h1 := self.any(0)
		self.emit(f"{v} := pick({s}, {h1})")
		self.strings.append(v)
		return true
	}

	return false
}

// Statements picked by numbers 14..20 of the chain: true when one was added.
fn var Gen.consume(pick Int, n &Names) Bool {
	l := n.l.clone()
	p := n.p.clone()
	w := n.w.clone()
	o := n.o.clone()

	if when(pick < 23, p) {
		v := self.fresh("b")
		self.emit(f"{v} := {["part", "tag0"][self.rng.int(0, 2)]}({p})")
		self.strings.append(v)
		return true
	}

	if when(pick < 24, l) {
		v := self.fresh("o")
		self.emit(f"{v} := first_of({l})")
		self.optionals.append(v)
		return true
	}

	if when(pick < 25, o) {
		self.emit(f"if q := {o} \{ print(q) \}")
		return true
	}

	if when(pick < 26, l) {
		h1 := self.moved()
		self.emit(f"grow({l}, {h1})")
		return true
	}

	if when(pick < 27, p) {
		h1 := self.moved()
		self.emit(f"rename({p}, {h1})")
		return true
	}

	if when(pick < 28, p) {
		v := self.fresh("w")
		self.emit(f"var {v} = wrap({p})")
		self.wrappers.append(v)
		return true
	}

	if when(pick < 29, w) {
		h1 := self.moved()
		self.emit(f"upd({w}, {h1})")
		return true
	}

	return false
}

// Statements picked by numbers 21..27 of the chain: true when one was added.
fn var Gen.capture(pick Int, n &Names) Bool {
	s := n.s.clone()
	l := n.l.clone()
	p := n.p.clone()
	w := n.w.clone()

	if when(pick < 30, s) {
		v := self.fresh("c")
		self.emit(f"{v} := () => {s}.length()\n\tprint(f\"\{{v}()\}\")")
		return true
	}

	if pick < 31 {
		v := self.fresh("c")
		h1 := self.moved()
		self.emit(f"{v} := ret_cl({h1})\n\tprint(f\"\{{v}()\}\")")
		return true
	}

	if when(pick < 32, l) {
		self.emit(f"for x in {l} \{ print(x) \}")
		return true
	}

	if when(pick < 33, l) {
		h1 := self.text("z", "i")
		self.emit(f"{l} = [{h1}]")
		return true
	}

	if when(pick < 34, p) {
		h1 := self.moved()
		self.emit(f"{p}.tags.append({h1})")
		return true
	}

	if when(pick < 35, w) {
		self.emit(f"if q := {w}.o \{ print(q) \}")
		return true
	}

	if pick < 37 {
		body := TEMPORARIES[self.index(TEMPORARIES.length())].replace(
			"K", f"{self.serial + 1}"
		)
		self.serial += 1
		self.temporary(body)
		return true
	}

	return false
}

// Statements picked by numbers 28..34 of the chain: true when one was added.
fn var Gen.special(pick Int, n &Names) Bool {
	s := n.s.clone()
	l := n.l.clone()
	p := n.p.clone()

	if when(pick == 37, l) {
		if self.rng.int(0, 2) == 0 {
			v := self.fresh("m")
			self.emit(f"{v} := {l}.length\n\tprint(f\"\{call_len({v})\}\")")
		} else {
			self.emit(f"print(f\"\{call_pop({l}.pop, {l})\}\")")
		}

		return true
	}

	if when(pick == 38, l) {
		v := self.fresh("e")
		h1 := self.text("ev", "a")
		self.emit(
			f"if not {l}.is_empty() \{\n\t\tvar {v} = {l}[0]\n\t\t{v} = {h1}\n\t\tprint({v})\n\t\}"
		)
		return true
	}

	if when(pick == 39, l) {
		v := self.fresh("v")
		h1 := self.text("pv", "b")

		if self.rng.int(0, 2) == 0 {
			self.emit(f"if var {v} = {l}[0]? \{\n\t\t{v} = {h1}\n\t\tprint({v})\n\t\}")
		} else {
			self.emit(
				f"if var {v} = {l}[0]? \{\n\t\t{v} = {h1}\n\t\tvoid {l}.pop()\n\t\}"
			)
		}

		return true
	}

	if when(when(pick == 40, l), s) {
		v := self.fresh("cb")
		self.emit(f"{v} := fn() Void \{ void {l}.pop() \}\n\trun_cb({v})\n\tprint({s})")
		return true
	}

	if when(pick == 41, p) {
		v := self.fresh("sh")
		self.emit(f"{v} Show := {p}\n\tprint({v}.show())")
		return true
	}

	if pick == 42 {
		v := self.fresh("ns")
		self.emit(
			f"var {v} = [1, 2]\n\tif var nv = {v}[0]? \{\n\t\tnv = 7\n\t\tprint(f\"\{nv\}\")\n\t\}"
		)
		return true
	}

	if s != "" {
		self.emit(f"print({s})")
		return true
	}

	return false
}

// Adds one statement. The chain of statements is tried in order, so a number that
// needs a name that is not in scope falls through to the next one that fits.
fn var Gen.step() Void {
	pick := self.rng.int(0, 44)
	s := self.any(0)
	l := self.any(1)
	p := self.any(2)
	w := self.any(3)
	o := self.any(4)
	names := Names(s: s.clone(), l: l.clone(), p: p.clone(), w: w.clone(), o: o.clone())
	if self.declare(pick, names) { return }
	if self.borrow(pick, names) { return }
	if self.consume(pick, names) { return }
	if self.capture(pick, names) { return }
	if self.special(pick, names) { return }
}

// One use of the temporary expression `body`: printed, bound, cloned, listed or passed.
fn var Gen.temporary(body &String) Void {
	use := self.rng.int(0, 5)
	l := self.any(1)

	if use == 0 {
		self.emit(f"print({body})")
	} else if use == 1 {
		v := self.fresh("b")
		self.emit(f"{v} := {body}")
		self.strings.append(v)
	} else if use == 2 {
		v := self.fresh("b")
		self.emit(f"{v} := {body}.clone()")
		self.strings.append(v)
	} else if use == 3 and l != "" {
		self.emit(f"{l}.append({body}.clone())")
	} else {
		self.emit(f"print(f\"\{peek({body})\}\")")
	}
}

// Reads every binding that is still whole, so none is reported as unused.
fn var Gen.finish() Void {
	for s in self.strings {
		if not self.dead.contains(s) {
			self.lines.append(f"print({s})")
		}
	}
	for l in self.lists {
		self.lines.append(f"print(f\"\{{l}.length()\}\")")
	}
	for p in self.records {
		self.lines.append(f"print({p}.name)")
	}
	for w in self.wrappers {
		self.lines.append(f"print({w}.p.name)")
	}
	for o in self.optionals {
		self.lines.append(f"if q := {o} \{ print(q) \}")
	}
}

fn program(seed Int) String {
	var g = Gen(seeded(seed), [], [], [], [], [], [], [], 0)
	for i in 0..g.rng.int(8, 18) { g.step() }
	g.finish()

	body := g.lines.map(line => f"\t{line}").join("\n")
	return f"{HEADER}fn main() Void \{\n{body}\n\}\n"
}

// Whether `line` has the shape every value prints with.
fn well_formed(line &String) Bool {
	if line == "" { return true }
	if line.parse_int() != null { return true }

	dash := line.index_of("-")
	if dash == null { return false }

	for c in line.slice(dash + 1, line.length()).chars() {
		if c < "a" or c > "j" { return false }
	}
	return true
}

// What the fuzz has counted.
type Tally {
	ran, rejected, failures Int
}

// The first thing wrong with a run: a nonzero exit, a printed line of the wrong shape,
// or a block left live at exit (the last such line wins); empty when nothing is.
fn problem_of(child &CommandOutput) String {
	var problem = ""
	if child.exit_code != 0 { problem = f"exit {child.exit_code}" }
	for line in (child.stdout.decode_utf8() or "").split("\n") {
		if not well_formed(line) { problem = f"printed {line}" }
	}
	for line in (child.stderr.decode_utf8() or "").split("\n") {
		if line.starts_with(
			"ms-rt live blocks at exit: "
		) and not line.ends_with(": 0") {
			problem = line.clone()
		}
	}
	return problem
}

// Runs the accepted program in one build type; returns what it printed.
fn run_build(var tally &Tally, ms, name, file, build &String) String {
	tally.ran += 1

	child := run(ms.clone(), ["run", file.clone(), "--build-type", build.clone()]).wait().get()
	problem := problem_of(child)

	if problem != "" {
		tally.failures += 1
		print(f"{name} ({build}): {problem}\n{file}")
	}

	return child.stdout.decode_utf8() or ""
}

// Whether the checker accepts the program; a rejection is counted, and a program that
// does not parse is this tool's bug.
fn accepted(var tally &Tally, ms, name, file &String) Bool {
	verdict := run(ms.clone(), ["check", "--only", "types", file.clone()]).wait()
	if verdict.is_ok() and verdict.get().exit_code == 0 { return true }

	tally.rejected += 1

	why := if verdict.is_ok() { verdict.get().stderr.decode_utf8() or "" } else { "" }

	if why.contains(": parse:") or why.contains("internal") {
		tally.failures += 1
		print(f"{name}: generated program is broken: {why}")
	}

	return false
}

// One generated program: checked, then run in Debug and Release, whose output must
// agree.
fn fuzz_one(var tally &Tally, ms, scratch &String, seed, index Int) Void {
	name := f"p{seed}_{index}"
	file := f"{scratch}/{name}.ms"
	void write_file(file, program(seed * 100000 + index)).wait().get()
	if not accepted(tally, ms, name, file) { return }

	debug := run_build(tally, ms, name, file, "debug")
	release := run_build(tally, ms, name, file, "release")

	if debug != release {
		tally.failures += 1
		print(f"{name}: Debug and Release print different output ({file})")
	}
}

fn main() Int {
	code := use_stats_runtime()
	if code != 0 { return code }

	root := working_directory().get()
	ms := tool_ms(root)
	scratch := temporary("ms-ownership-fuzz-").get()
	args := arguments()
	seed := if args.is_empty() { 1 } else { args[0].parse_int() or 1 }
	count := if args.length() > 1 { args[1].parse_int() or 200 } else { 200 }
	var tally = Tally(ran: 0, rejected: 0, failures: 0)
	for i in 0..count { fuzz_one(tally, ms.clone(), scratch.path(), seed, i) }
	print(
		f"ownership-fuzz: {tally.ran} runs, {tally.rejected} programs rejected by the checker, {tally.failures} failing"
	)
	if tally.ran == 0 or tally.failures > 0 { return 1 }

	return 0
}
