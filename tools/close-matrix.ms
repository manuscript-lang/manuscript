// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run

// Close-once matrix (`make close-matrix`): generates one program for each combination
// of a resource shape (a bare resource, a nullable, a List, a record or a Result
// holding one) and a language construct that ends or moves its life (scope end, early
// return, `try` error, loop exits, reassignment, by-value argument, generic
// pass-through, returned owner, closure capture, escaping closure, promise capture,
// explicit close). A combination the checker rejects is fine; anything `ms check`
// accepts must run and close every resource it made exactly once, in Debug and Release.
// The oracle needs no expected output per case: `mk` prints `made-N`, the idempotent
// `close` prints `closed-N` the first time only, and every made id must close as often
// as it was made. A new construct that moves, drops or closes a value belongs in
// constructs() below. MS names the ms that runs the programs (default
// .artifacts/build/ci/src/cli/ms). Usage: ms run tools/close-matrix.ms [-- name-filter]
import (
	map_concurrent from "@std/concurrency/resilience.ms",
	stdout from "@std/io/io.ms",
	arguments, working_directory from "@std/os/env.ms",
	temporary, write_file from "@std/os/fs.ms",
	run from "@std/os/process.ms",
	system_info from "@std/os/system.ms",

	tool_ms from "./lib.ms",
)

HEADER := """
import Closeable, print from "@std/core.ms"
import promise from "@std/concurrency/promise.ms"
import sleep, milliseconds from "@std/time.ms"

type Marker {
    id Int
    open Bool
}

fn move Marker.close() Void! {
    if self.open {
        self.open = false
        print(f"closed-{self.id}")
    }
}

type Holder {
    m Marker
}

enum Slot {
    Full(m Marker)
    Empty
}

fn mk_nested(id Int) List[Marker?] {
    return [mk(id)]
}

fn mk_map(id Int) Map[Int, Marker] {
    var m = Map[Int, Marker]()
    m.add(0, mk(id))
    return m
}

fn mk(id Int) Marker {
    print(f"made-{id}")
    return Marker(id, true)
}

fn flag() Bool { return true }

fn fail() Void! { return error(Error("x")) }

fn ident[X](move x X) X { return x }

fn pass[X](move x X) Void { return }
"""

type Shape {
	name, ty, make String
}

type Construct {
	name, defs, body, only String
}

fn shapes() List[Shape] {
	return [
		Shape("bare", "Marker", "mk(@ID@)"),
		Shape("optional", "Marker?", "mk(@ID@)"),
		Shape("list", "List[Marker]", "[mk(@ID@)]"),
		Shape("record", "Holder", "Holder(mk(@ID@))"),
		Shape("result", "Marker!Error", "ok(mk(@ID@))"),
		Shape("map", "Map[Int, Marker]", "mk_map(@ID@)"),
		Shape("enum", "Slot", "Full(mk(@ID@))"),
		Shape("nested", "List[Marker?]", "mk_nested(@ID@)"),
	]
}

// The constructs, one row each: name | shape it is limited to (empty for every shape) |
// declarations | body.
CONSTRUCTS := [
	"scope_end |  |  | x @TY@ := @M1@\n    see(x)",
	"early_return |  |  | x @TY@ := @M1@\n    if flag() {\n        return ok()\n    }\n    see(x)",
	"try_error |  |  | x @TY@ := @M1@\n    fail()?\n    see(x)",
	"loop_break |  |  | for i in 0..3 {\n        x @TY@ := @M1@\n        if i == 1 {\n            break\n        }\n        see(x)\n    }",
	"loop_continue |  |  | for i in 0..3 {\n        x @TY@ := @M1@\n        if i == 1 {\n            continue\n        }\n        see(x)\n    }",
	"while_loop |  |  | var i = 0\n    while i < 2 {\n        x @TY@ := @M1@\n        see(x)\n        i += 1\n    }",
	"loop_try_error |  |  | for i in 0..3 {\n        x @TY@ := @M1@\n        fail()?\n        see(x)\n    }",
	"nested_scope |  |  | if flag() {\n        x @TY@ := @M1@\n        see(x)\n    }",
	"loop_condition_try |  |  | x @TY@ := @M1@\n    var i = 0\n    while i < (fail_int()?) {\n        see(x)\n        i += 1\n    }",
	"break_nested_arms |  |  | for i in 0..3 {\n        x @TY@ := @M1@\n        if i == 0 {\n            if flag() {\n                break\n            }\n            continue\n        }\n        see(x)\n    }",
	"continue_nested_arms |  |  | for i in 0..3 {\n        x @TY@ := @M1@\n        if i == 0 {\n            if flag() {\n                continue\n            }\n            break\n        }\n        see(x)\n    }",
	"moved_in_one_branch_back_edge |  |  | var x @TY@ = @M1@\n    for i in 0..2 {\n        if i == 0 {\n            pass(x)\n            x = @M2@\n        }\n    }\n    see(x)",
	"moved_in_one_branch_exit |  |  | x @TY@ := @M1@\n    for i in 0..2 {\n        if i == 1 {\n            pass(x)\n            return ok()\n        }\n    }\n    see(x)",
	"loop_return |  |  | for i in 0..2 {\n        x @TY@ := @M1@\n        if flag() {\n            return ok()\n        }\n        see(x)\n    }",
	"two_locals_try |  |  | x @TY@ := @M1@\n    y @TY@ := @M2@\n    fail()?\n    see(x)\n    see(y)",
	"boxed |  | type Box {\n    v @TY@\n} | b := Box(@M1@)\n    fail()?\n    see(b.v)",
	"boxed_overwrite |  | type Box {\n    v @TY@\n} | var b = Box(@M1@)\n    b.v = @M2@\n    see(b.v)",
	"in_list |  |  | xs List[@TY@] := [@M1@, @M2@]\n    fail()?\n    see_all(xs)",
	"cancel_borrowed |  | fn hold(x @TY@) Void! {\n    sleep(milliseconds(60000)).wait()?\n    return ok()\n} | x @TY@ := @M1@\n    p := promise(() => hold(x))\n    p.cancel()\n    void p.wait()",
	"cancel_owned |  | fn hold(x @TY@) Void! {\n    sleep(milliseconds(60000)).wait()?\n    return ok()\n} | p := promise(() => hold(@M1@))\n    p.cancel()\n    void p.wait()",
	"cancel_local |  | fn hold() Void! {\n    x @TY@ := @M1@\n    sleep(milliseconds(60000)).wait()?\n    see(x)\n    return ok()\n} | p := promise(() => hold())\n    p.cancel()\n    void p.wait()",
	"cancel_dropped |  | fn hold() Void! {\n    x @TY@ := @M1@\n    sleep(milliseconds(60000)).wait()?\n    see(x)\n    return ok()\n} | void promise(() => hold())",
	"fn_value_temporary |  |  | f := see\n    f(@M1@)",
	"fn_value_lambda |  |  | f := fn(v @TY@) Void { see(v) }\n    f(@M1@)",
	"fn_value_named |  |  | f := see\n    x @TY@ := @M1@\n    f(x)",
	"method_temporary |  | type Sink {\n    n Int\n}\n\nfn Sink.take(move v @TY@) Void { return }\n\nfn Sink.take_later(move v @TY@, n Int) Void { return } | Sink(0).take(@M1@)",
	"method_later_try |  | type Sink {\n    n Int\n}\n\nfn Sink.take(move v @TY@) Void { return }\n\nfn Sink.take_later(move v @TY@, n Int) Void { return } | Sink(0).take_later(@M1@, fail_int()?)",
	"method_bound_later_try |  | type Sink {\n    n Int\n}\n\nfn Sink.take_later(move v @TY@, n Int) Void { return } | s := Sink(0)\n    f := s.take_later\n    f(@M1@, fail_int()?)",
	"two_resources_try |  | fn both(move a @TY@, move b @TY@, n Int) Void { return } | both(@M1@, @M2@, fail_int()?)",
	"generic_later_try |  | fn gboth[X](move a X, n Int) Void { return } | gboth[@TY@](@M1@, fail_int()?)",
	"generic_to_optional |  | fn opt_of[X](move x X) X? { return x } | r := opt_of[@TY@](@M1@)\n    if r != null {\n        return ok()\n    }",
	"generic_to_optional_named |  | fn opt_of[X](move x X) X? { return x } | x @TY@ := @M1@\n    r := opt_of[@TY@](x)\n    if r != null {\n        return ok()\n    }",
	"generic_to_list |  | fn list_of[X](move x X) List[X] { return [x] } | r := list_of[@TY@](@M1@)\n    fail()?\n    see_all(r)",
	"generic_to_result |  | fn res_of[X](move x X) X!Error { return ok(x) } | r := res_of[@TY@](@M1@)\n    fail()?\n    if r.is_ok() {\n        return ok()\n    }",
	"interface_param | bare | fn via(move c Closeable) Void { return } | via(@M1@)",
	"interface_param_later_try | bare | fn via(move c Closeable, n Int) Void { return } | via(@M1@, fail_int()?)",
	"bounded_generic | bare | fn gen[X Closeable](move x X) Void { return } | gen(@M1@)",
	"destructure | record |  | {m} := @M1@\n    fail()?\n    see_marker(m)",
	"match_enum_return | enum |  | x @TY@ := @M1@\n    match x {\n        Full(m) => return ok()\n        Empty => return ok()\n    }",
	"match_enum_temporary | enum |  | match @M1@ {\n        Full(m) => see_marker(m)\n        Empty => return ok()\n    }",
	"reassign |  |  | var x @TY@ = @M1@\n    x = @M2@\n    see(x)",
	"reassign_branch |  |  | var x @TY@ = @M1@\n    if flag() {\n        x = @M2@\n    }\n    see(x)",
	"argument_temporary |  |  | see(@M1@)",
	"argument_named |  |  | x @TY@ := @M1@\n    see(x)\n    see(x)",
	"two_arguments_try |  | fn two(move a @TY@, n Int) Void { return } | two(@M1@, fail_int()?)",
	"returned_whole |  | fn give() @TY@ {\n    x @TY@ := @M1@\n    return x\n} | y := give()\n    see(y)",
	"returned_conditional |  | fn give(f Bool) @TY@ {\n    x @TY@ := @M1@\n    z @TY@ := @M2@\n    if f {\n        return x\n    }\n    return z\n} | y := give(flag())\n    see(y)",
	"returned_temporary |  | fn give() @TY@ {\n    return @M1@\n} | y := give()\n    see(y)",
	"generic_pass_temporary |  |  | pass[@TY@](@M1@)",
	"generic_pass_named |  |  | x @TY@ := @M1@\n    pass(x)",
	"generic_ident_temporary |  |  | y @TY@ := ident(@M1@)\n    see(y)",
	"generic_ident_named |  |  | x @TY@ := @M1@\n    y := ident(x)\n    see(y)",
	"discard_underscore |  |  | _ @TY@ := @M1@",
	"closure_borrow |  |  | x @TY@ := @M1@\n    f := () => see(x)\n    f()",
	"closure_escape |  | fn make() fn() Void {\n    x @TY@ := @M1@\n    return () => see(x)\n} | f := make()\n    f()",
	"closure_escape_unused |  | fn make() fn() Void {\n    x @TY@ := @M1@\n    return () => see(x)\n} | f := make()\n    f()",
	"promise_capture |  |  | x @TY@ := @M1@\n    p := promise(() => seeok(x))\n    p.wait()?",
	"promise_result |  | fn produce() @TY@! { return ok(@M1@) } | p := promise(() => produce())\n    y := p.wait()?\n    see(y)",
	"promise_result_dropped |  | fn produce() @TY@! { return ok(@M1@) } | p := promise(() => produce())\n    void p.wait()",
	"explicit_close | bare |  | var x = @M1@\n    x.close()?",
	"explicit_close_reassign | bare |  | var x = @M1@\n    x.close()?\n    x = @M2@\n    see(x)",
	"interface_view | bare |  | var x Closeable = @M1@\n    x.close()?",
	"if_let | optional |  | x @TY@ := @M1@\n    if m := x {\n        see_marker(m)\n    }",
	"match_optional | optional |  | x @TY@ := @M1@\n    match x {\n        m => see_marker(m)\n        null => return ok()\n    }",
	"field_move | record |  | h := @M1@\n    see_marker(h.m)",
	"field_overwrite | record |  | var h = @M1@\n    h.m = mk(2)\n    see(h)",
	"list_for | list |  | xs := @M1@\n    for m in xs {\n        see_marker(m)\n    }",
	"list_for_break | list |  | xs := @M1@\n    for m in xs {\n        break\n    }",
	"result_match | result |  | r @TY@ := @M1@\n    match r {\n        ok(m) => see_marker(m)\n        error(e) => return ok()\n    }"
]

// The `index`th `|`-separated field of a table row, trimmed.
fn field_of(row String, index Int) String {
	return row.split("|")[index].trim().clone()
}

fn constructs() List[Construct] {
	return CONSTRUCTS.map(
		row => Construct(
			name: field_of(row, 0),
			only: field_of(row, 1),
			defs: field_of(row, 2),
			body: field_of(row, 3),
		)
	)
}

// The program for `construct` applied to `shape`.
fn program(shape Shape, construct Construct) String {
	see := "fn see(x @TY@) Void { return }\n\nfn see_all(xs List[@TY@]) Void { return }\n\nfn seeok(x @TY@) Void! { return ok() }\n\nfn see_marker(m Marker) Void { return }\n\nfn fail_int() Int! { return error(Error(\"x\")) }\n"
	m1 := shape.make.replace("@ID@", "1")
	m2 := shape.make.replace("@ID@", "2")
	var text = f"{HEADER}\n{see}\n{construct.defs}\n\nfn body() Void! \{\n    {construct.body}\n    return ok()\n\}\n\nfn run() Void \{\n    void body()\n\}\n\nexport fn main() Int \{\n    run()\n    return 0\n\}\n"
	text = text.replace("@TY@", shape.ty).replace("@M1@", m1).replace("@M2@", m2)
	return text
}

// How many times `prefix` + `id` appears as a line.
fn count(lines List[String], prefix String) Map[String, Int] {
	var counts = Map[String, Int]()

	for line in lines {
		if not line.starts_with(prefix) { continue }

		key := line.trim()
		counts.add(key.clone(), counts.get_or(key.clone(), 0) + 1)
	}

	return counts
}

// One combination to try and what happened when it ran: counts, and the lines to print
// in order.
type Cell {
	shape Shape
	construct Construct
	name String
}

type Tally {
	checked, rejected, failures Int
	lines List[String]
}

// The tally of one combination the checker rejected; a program that does not parse is
// this tool's bug.
fn rejection_of(why, name String, show Bool, filter String) Tally {
	var tally = Tally(0, 1, 0, [])

	if why.contains(": parse:") {
		tally.failures += 1
		tally.lines.append(f"generated: {name} does not parse: {why}\n")
	} else if show or filter != "" {
		tally.lines.append(f"rejected {name}: {why.split("\n")[0]}\n")
	}

	return tally
}

// Whether every resource made was closed exactly once.
fn closed_once(lines List[String]) Bool {
	made := count(lines, "made-")
	closed := count(lines, "closed-")
	if closed.length() != made.length() { return false }

	return made.keys().all(
		key => (
			made.get_or(key.clone(), 0) == closed.get_or(
				f"closed-{key.slice(5, key.length())}",
				0,
			)
		)
	)
}

// The tally of the accepted program run in one build type.
fn build_tally(ms, name, file, build String) Tally {
	var tally = Tally(1, 0, 0, [])
	ran := run(ms.clone(), ["run", file.clone(), "--build-type", build.clone()]).wait()

	if ran.is_error() {
		tally.failures += 1
		tally.lines.append(f"run: {name} ({build}) could not run {ms}\n")
		return tally
	}

	child := ran.get()

	if child.exit_code != 0 {
		tally.failures += 1

		why := child.stderr.decode_utf8() or ""
		(
			tally
			.lines
			.append(
				f"exit: {name} ({build}) passed `ms check` but failed: {why}\n"
			)
		)
		return tally
	}

	lines := (child.stdout.decode_utf8() or "").split("\n").map(line => line.clone())

	if not closed_once(lines.clone()) {
		tally.failures += 1
		(
			tally
			.lines
			.append(
				f"ownership: {name} ({build}) made {count(lines.clone(), "made-").length()} ids and closed {count(lines, "closed-").length()}; each resource must close once ({file})\n"
			)
		)
	}

	return tally
}

// Adds `other` to `tally`.
fn add(var tally Tally, other Tally) Void {
	tally.checked += other.checked
	tally.rejected += other.rejected
	tally.failures += other.failures
	tally.lines.extend(other.lines)
}

// Runs one combination: `ms check`, then the program in Debug and Release. Independent
// of every other combination, so the matrix runs them concurrently.
fn verify(ms, scratch String, cell Cell, show Bool, filter String) Tally {
	name := cell.name.clone()
	file := f"{scratch}/{name}.ms"
	void write_file(file, program(cell.shape.clone(), cell.construct.clone())).wait().get()

	verdict := run(ms.clone(), ["check", "--only", "types", file.clone()]).wait()

	if verdict.is_error() or verdict.get().exit_code != 0 {
		why := if verdict.is_ok() { verdict.get().stderr.decode_utf8() or "" } else { "" }
		return rejection_of(why, name, show, filter)
	}

	var tally = Tally(0, 0, 0, [])
	for build in ["debug", "release"] { add(tally, build_tally(ms, name, file, build)) }
	return tally
}

// The combinations of shapes and constructs whose name contains `filter`.
fn cells_of(filter String) List[Cell] {
	var cells List[Cell] = []

	for shape in shapes() {
		for construct in constructs() {
			if construct.only != "" and construct.only != shape.name { continue }

			name := f"{construct.name}_{shape.name}"
			if filter == "" or name.contains(filter) {
				cells.append(Cell(shape.clone(), construct.clone(), name))
			}
		}
	}

	return cells
}

fn main() Int {
	root := working_directory().get()
	ms := tool_ms(root)
	scratch := temporary("ms-close-matrix-").get()
	words := arguments().map(word => word.clone())
	show := words.contains("rejects")
	filter := (words.filter(word => word != "rejects").last() or "").clone()

	// Each combination compiles and links two programs, so the matrix is bound by the
	// build, not by this loop: run as many at a time as there are cores.
	scratch_path := scratch.path()
	cells := cells_of(filter.clone())
	tallies := map_concurrent(
		cells,
		system_info().cpu_count,
		cell => verify(
			ms.clone(),
			scratch_path.clone(),
			cell,
			show,
			filter.clone(),
		),
	).get()
	var total = Tally(0, 0, 0, [])
	for tally in tallies { add(total, tally) }
	for line in total.lines { void stdout().write(line.clone()).get() }
	void (
		stdout()
		.write(
			f"close-matrix: {total.checked} runs, {total.rejected} combinations rejected by the checker, {total.failures} failing\n"
		)
		.get()
	)

	if total.checked == 0 {
		print("no combination ran")
		return 1
	}

	if total.failures > 0 { return 1 }

	return 0
}
