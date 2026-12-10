// Deterministic generators of small Manuscript programs for differential testing
// (SplitMix64 stream, so a seed gives the program it always gave).
//
// * `program(seed)`: a well-typed program over Int, Float, Bool, String and `List[Int]`
//   expression trees, loops and a few recursive helpers. Checked Int arithmetic is tracked while
//   generating so most programs finish; roughly one in five ends in a deliberate fault
//   (overflow, division by zero, index out of range) after printing its earlier results.
// * `type_error(seed)`: the same kind of program with one injected type error.
// * `syntax_error(seed)`: the same kind of program with one text mutation.
//
// The output of every generated program is recorded from the oracle, so the generators
// only have to produce programs the oracle accepts or rejects the same way every time.
import (
	Gen,
	IntVar,
	ListVar,
	StrVar,
	bool_expr,
	braced,
	float_expr,
	gen_new,
	id,
	int_code,
	list_expr,
	safe_int,
	str_expr from "./fuzz_expr.ms",
	Rng, below, chance, index_below, pick, range, rng_new from "./fuzz_rng.ms",
	sorted_unique from "./tags.ms",
)

// A generated program and the feature tags it exercises.
export type Generated {
	source String
	tags List[String]
}

HELPER_FACT String := "fn fact(n Int) Int {\n    if n <= 1 {\n        return 1\n    }\n    return n * fact(n - 1)\n}\n"
HELPER_FIB String := "fn fib(n Int) Int {\n    var a = 0\n    var b = 1\n    var i = 0\n    while i < n {\n        next := a + b\n        a = b\n        b = next\n        i += 1\n    }\n    return a\n}\n"
HELPER_GCD String := "fn gcd(a Int, b Int) Int {\n    if b == 0 {\n        return a\n    }\n    return gcd(b, a % b)\n}\n"
HELPER_COLLATZ String := "fn collatz(start UInt) Int {\n    var n = start\n    var steps = 0\n    while n != 1 {\n        if n % 2 == 0 {\n            n = n / 2\n        } else {\n            n = 3 * n + 1\n        }\n        steps += 1\n    }\n    return steps\n}\n"
// Statements that are each rejected by the checker, to splice into a valid program.
TYPE_ERRORS List[String] := [
	"    bad Int := \"text\"", "    bad := 1 + \"one\"",
	"    bad := undefined_name + 1", "    bad := missing_function(3)",
	"    bad String := 5", "    bad := [1, \"two\"]", "    bad := 1.5 + 2",
	"    bad := true + 1", "    bad := say(1, 2)",
	"    bad := \"abc\".no_such_method()", "    fixed := 1\n    fixed = 2",
	"    bad := (1 < 2) < 3", "    bad Bool := 1", "    bad := not 5",
	"    bad := [1, 2][\"x\"]", "    bad := 1 and 2",
	"    if 1 {\n        say(\"truthy\")\n    }", "    bad := say",
	"    return \"not an int\"", "    bad := Map[Int, Int]().get(1, 2, 3)"
]

fn say_line(name &String) String {
	return "    say(f\"" + name + " = " + braced(name) + "\")"
}

fn statement(var g &Gen) Void {
	statement_body(g)
	g.bounds.append(g.out.length().to_int() or 0)
}

fn int_statement(var g &Gen) Void {
	e := safe_int(g, 3)
	name := id(g, "i")
	g.out.append(f"    {name} := {e.code}")
	g.out.append(say_line(name))
	g.ints.append(IntVar(name: name.clone(), value: e.value))
	g.tags.append("numbers")
}

fn float_statement(var g &Gen) Void {
	code := float_expr(g, 3)
	name := id(g, "f")
	g.out.append(f"    {name} := {code}")
	g.out.append(say_line(name))
	g.floats.append(name.clone())
	g.tags.append("numbers")
}

fn string_statement(var g &Gen) Void {
	e := str_expr(g, 3)
	name := id(g, "s")
	g.out.append(f"    {name} := {e.code}")
	g.out.append("    say(f\"" + name + " = [" + braced(name) + "]\")")
	g.strs.append(StrVar(name: name.clone(), chars: e.chars))
	g.tags.append("strings")
	g.tags.append("interpolation")
}

fn bool_statement(var g &Gen) Void {
	code := bool_expr(g, 3)
	name := id(g, "b")
	g.out.append(f"    {name} := {code}")
	g.out.append(say_line(name))
	g.bools.append(name.clone())
}

fn list_statement(var g &Gen) Void {
	e := list_expr(g, 2)
	name := id(g, "l")
	g.out.append(f"    {name} := {e.code}")
	g.out.append(
		"    say(f\"" + name + " = " + braced(name) + " len " + braced(
			name + ".length()"
		) + "\")"
	)
	g.lists.append(ListVar(name: name.clone(), items: e.items.clone()))
	g.tags.append("lists")
}

fn comparison_statement(var g &Gen) Void {
	a := safe_int(g, 2)
	b := safe_int(g, 2)
	g.out.append(
		"    say(f\"" + braced(a.code) + " " + braced(b.code) + " " + braced(
			"(" + a.code + " < " + b.code + ")"
		) + " sum " + braced(a.code + " + " + b.code) + "\")"
	)
	g.tags.append("interpolation")
}

fn statement_body(var g &Gen) Void {
	which := below(g.rng, 16)
	if which <= 3 { return int_statement(g) }
	if which <= 5 { return float_statement(g) }
	if which <= 7 { return string_statement(g) }
	if which <= 9 { return bool_statement(g) }
	if which <= 11 { return list_statement(g) }
	if which == 12 { return loop_statement(g) }
	if which == 13 { return branch_statement(g) }
	if which == 14 { return helper_call(g) }

	comparison_statement(g)
}

fn loop_statement(var g &Gen) Void {
	n := range(g.rng, 0, 8)
	k := range(g.rng, -5, 9)
	name := id(g, "acc")
	kind := below(g.rng, 3)
	g.tags.append("control-flow")

	if kind == 0 {
		g.out.append(f"    var {name} = 0")
		g.out.append(f"    for i in 0..{n} " + "{")
		g.out.append(f"        {name} += i * {int_code(k)}")
		g.out.append("    }")
		g.out.append(say_line(name))
		return
	}

	if kind == 1 {
		g.out.append(f"    var {name} = 0")
		g.out.append(f"    var step{name} = 0")
		g.out.append(f"    while step{name} < {n} " + "{")
		g.out.append(f"        step{name} += 1")
		g.out.append(f"        {name} += step{name} * step{name} + {int_code(k)}")
		g.out.append("    }")
		g.out.append(say_line(name))
		return
	}

	if g.lists.is_empty() { return }

	l := g.lists[index_below(g.rng, g.lists.length())].clone()
	g.out.append(f"    var {name} = 0")
	g.out.append(f"    for x in {l.name} " + "{")
	g.out.append("        if x % 2 == 0 {")
	g.out.append(f"            {name} += x")
	g.out.append("        } else {")
	g.out.append(f"            {name} -= 1")
	g.out.append("        }")
	g.out.append("    }")
	g.out.append(say_line(name))
}

fn branch_statement(var g &Gen) Void {
	cond := bool_expr(g, 2)
	a := str_expr(g, 1)
	b := str_expr(g, 1)
	g.tags.append("control-flow")
	g.out.append(f"    if {cond} " + "{")
	g.out.append(f"        say({a.code})")
	g.out.append("    } else {")
	g.out.append(f"        say({b.code})")
	g.out.append("    }")
}

fn helper_call(var g &Gen) Void {
	g.tags.append("functions")

	which := below(g.rng, 4)

	if which == 0 {
		n := range(g.rng, 0, 20)
		g.helpers.append(HELPER_FACT.clone())
		g.out.append(
			"    say(f\"fact(" + f"{n}" + ") = " + braced(
				f"fact({n})"
			) + "\")"
		)
		return
	}

	if which == 1 {
		n := range(g.rng, 0, 60)
		g.helpers.append(HELPER_FIB.clone())
		g.out.append("    say(f\"fib(" + f"{n}" + ") = " + braced(f"fib({n})") + "\")")
		return
	}

	if which == 2 {
		a := range(g.rng, 1, 5000)
		b := range(g.rng, 1, 5000)
		g.helpers.append(HELPER_GCD.clone())
		g.out.append(
			"    say(f\"gcd(" + f"{a}, {b}" + ") = " + braced(
				f"gcd({a}, {b})"
			) + "\")"
		)
		return
	}

	n := range(g.rng, 1, 3000)
	g.helpers.append(HELPER_COLLATZ.clone())
	g.out.append(
		"    say(f\"collatz(" + f"{n}" + ") = " + braced(
			f"collatz({n})"
		) + "\")"
	)
}

// A last statement that must fault, after everything above has printed.
fn fault_statement(var g &Gen) Void {
	g.tags.append("faults")

	big := id(g, "big")
	kind := below(g.rng, 7)
	k := range(g.rng, 1, 5)

	if kind == 0 {
		g.out.append(f"    {big} := 9223372036854775807")
		g.out.append("    say(f\"" + braced(f"{big} + {k}") + "\")")
	} else if kind == 1 {
		g.out.append(f"    {big} := 9223372036854775807")
		g.out.append("    say(f\"" + braced(f"{big} * {k + 1}") + "\")")
	} else if kind == 2 {
		g.out.append(f"    {big} := -9223372036854775808")
		g.out.append("    say(f\"" + braced(f"{big} - {k}") + "\")")
	} else if kind == 3 {
		g.out.append(f"    {big} := -9223372036854775808")
		g.out.append("    say(f\"" + braced(f"-{big}") + "\")")
	} else if kind == 4 {
		a := safe_int(g, 2)
		g.out.append(f"    {big} := {a.code} - {a.code}")
		g.out.append("    say(f\"" + braced(f"{a.code} / {big}") + "\")")
	} else if kind == 5 {
		a := safe_int(g, 2)
		g.out.append(f"    {big} := {a.code} - {a.code}")
		g.out.append("    say(f\"" + braced(f"{a.code} % {big}") + "\")")
	} else if g.lists.is_empty() {
		g.out.append(f"    {big} := [1, 2, 3]")
		g.out.append("    say(f\"" + braced(f"{big}[{3 + k}]") + "\")")
	} else {
		l := g.lists[index_below(g.rng, g.lists.length())].clone()
		g.out.append(
			"    say(f\"" + braced(
				f"{l.name}[{(l.items.length().to_int() or 0) + k}]"
			) + "\")"
		)
	}
}

fn assemble(g &Gen, seed Int) Generated {
	var source = f"// Generated by ms-conform fuzz, seed {seed}.\n"
	source += "import stdout from \"@std/io/io.ms\"\n"
	source += "\nfn say(text &String) Void {\n    void stdout().write(f\"{text}\\n\")\n}\n\n"

	var seen = List[String]()

	for helper in g.helpers {
		if not seen.contains(helper) {
			source += helper + "\n"
			seen.append(helper.clone())
		}
	}

	source += "export fn main() Int {\n"
	for line in g.out { source += line + "\n" }
	source += "    return 0\n}\n"
	return Generated(source: source, tags: sorted_unique(g.tags))
}

// A valid program for `seed`.
export fn program(seed Int) Generated {
	var g = gen_new(seed)
	count := 6 + below(g.rng, 14)
	for _index in 0..count { statement(g) }
	if chance(g.rng, 20) { fault_statement(g) }
	return assemble(g, seed)
}

// A program with one injected type error; checking it must fail the same way every
// time.
export fn type_error(seed Int) Generated {
	var g = gen_new(seed ^ 0x5eed)
	count := 2 + below(g.rng, 6)
	for _index in 0..count { statement(g) }

	at := if not g.bounds.is_empty() {
		g.bounds[index_below(g.rng, g.bounds.length())]
	} else {
		0
	}
	error := pick(g.rng, TYPE_ERRORS)
	g.out.insert(at.to_uint64() or 0, error.clone())
	g.tags.append("diagnostics")
	g.tags.append("types")
	return assemble(g, seed)
}

// `line` without its first `text`.
fn without_first(line, text &String) String {
	at := line.index_of(text)
	if at == null { return line.clone() }

	return line.slice(0, at) + line.slice(at + text.length(), line.length())
}

// `line` changed by the mutation numbered `which` (0..8); one of them leaves it as is
// except for `==` where it had `=`.
fn mutate(var rng &Rng, line &String, which Int) String {
	chars := line.chars().map(c => c.clone())
	if which == 0 { return "" }

	if which == 1 and not chars.is_empty() {
		skip := index_below(rng, chars.length())
		return (0..chars.length()).filter(index => index != skip).map(
			index => chars[index].clone()
		).join("")
	}

	if which == 2 { return line + ")" }
	if which == 3 { return line + " +" }
	if which == 4 { return "  " + line }
	if which == 5 { return without_first(line, "(") }
	if which == 6 { return without_first(line, "\"") }
	if which == 7 { return line + ":" }

	return line.replace(" = ", " == ")
}

// The index of the first line of `main`'s body.
fn body_start(lines &List[String]) UInt {
	for index in 0..lines.length() {
		if lines[index].starts_with("export fn main") { return index + 1 }
	}
	return 0
}

// A valid program mutated at the text level; the oracle decides how it fails.
export fn syntax_error(seed Int) Generated {
	var g = gen_new(seed ^ 0xbad)
	count := 2 + below(g.rng, 5)
	for _index in 0..count { statement(g) }

	valid := assemble(g, seed)
	var rng = rng_new(seed ^ 0xf00d)
	var lines = valid.source.split("\n")
	lines.pop()

	start := body_start(lines.clone())
	at := start + index_below(rng, lines.length() - start)
	lines[at] = mutate(rng, lines[at].clone(), below(rng, 9))
	return Generated(
		source: lines.join("\n") + "\n",
		tags: ["diagnostics", "fuzz", "layout", "parser"]
	)
}
