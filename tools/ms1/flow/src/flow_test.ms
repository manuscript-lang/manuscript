import (
	expect_equal, expect_true from "@std/test/test.ms",

	ST_LIVE, ST_MAYBE, ST_MOVED, analyze, step from "./facts.ms",
	FE_COPY,
	FE_DEF,
	FE_END,
	FE_MOVE,
	FE_TEMP,
	Flow,
	build,
	build_with_context,
	cloned_of,
	flow_context_new from "./flow.ms",
	check_ast from "@hir/check.ms",
	HIR_NONE, HK_IFACE_BOX, HK_LIST_LIT, HK_LOCAL_GET, HirModule from "@hir/hir.ms",
	parse from "@syntax/parser.ms",
)

fn checked(src &String) HirModule {
	return check_ast(parse(0, src))
}

fn local(hir &HirModule, func Int, name &String) UInt32 {
	for i in 0..hir.funcs[func].local_names.length().to_int_wrapping() {
		if hir.funcs[func].local_names[i] == name { return i.to_uint32() or 0 }
	}
	return 4294967295
}

// The state of `place` after the events of every block that returns, joined.
fn state_at_exit(flow &Flow, place UInt32) UInt8 {
	facts := analyze(flow)
	var joined = ST_MOVED
	var first = true

	for b in 0..flow.blocks.length().to_int_wrapping() {
		if not facts.reachable[b] { continue }

		var state = facts.entry[b].clone()

		for event in flow.blocks[b].events {
			if event.kind == FE_END and event.place == place { continue }

			step(flow, facts.taken, facts.alias, facts.soft, state, event)
		}

		returns := flow.blocks[b].succs.contains(1)

		if returns and first {
			joined = state[place.to_int()]
			first = false
		} else if returns and joined != state[place.to_int()] {
			joined = ST_MAYBE
		}
	}

	return joined
}

test "a returned owner is defined, moved, then its scope ends" {
	hir := checked("""
	fn f() String {
		s := "hello"
		return s
	}
""")
	flow := build(
		hir, hir.funcs[0], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	s := local(hir, 0, "s")
	kinds := flow.blocks[0].events.filter(e => e.place == s).map(e => e.kind)
	expect_equal(kinds, [FE_DEF, FE_MOVE, FE_END])?
}

test "an owner moved on one branch is maybe moved after the join" {
	hir := checked("""
	fn eat(move text String) Int {
		return text.length()
	}

	fn f(c Bool) Int {
		s := "hello"
		if c {
			n := eat(s)
		}
		return 0
	}
""")
	flow := build(
		hir, hir.funcs[1], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?
	expect_equal(state_at_exit(flow, local(hir, 1, "s")), ST_MAYBE)?
}

test "an owner moved on every path is moved at exit" {
	hir := checked("""
	fn eat(move text String) Int {
		return text.length()
	}

	fn f() Int {
		s := "hello"
		return eat(s)
	}
""")
	flow := build(
		hir, hir.funcs[1], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(state_at_exit(flow, local(hir, 1, "s")), ST_MOVED)?
}

test "an owner never moved stays live" {
	hir := checked("""
	fn f() Int {
		s := "hello"
		return s.length()
	}
""")
	flow := build(
		hir, hir.funcs[0], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(state_at_exit(flow, local(hir, 0, "s")), ST_LIVE)?
}

test "a field bound and assigned again is a partial move" {
	hir := checked("""
	type Cx {
		names List[String]
		n Int
	}

	fn run(var cx Cx) Void {
		saved := cx.names
		cx.names = []
		cx.names = saved
		cx.n = 1
	}
""")
	flow := build(
		hir, hir.funcs[0], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	facts := analyze(flow)
	saved := local(hir, 0, "saved")
	expect_equal(facts.alias[saved.to_int()], saved)?
}

test "a field read through a narrowed optional aliases the optional's owner" {
	hir := checked("""
	type Node {
		v Int
		next Node?
	}

	fn walk() Int {
		var n Node? = Node(1, Node(5, null))
		nn := n
		if nn != null {
			m := nn.next
			if m != null { return m.v }
		}
		return 0
	}
""")
	flow := build(
		hir, hir.funcs[0], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	facts := analyze(flow)
	n := local(hir, 0, "n")
	nn := local(hir, 0, "nn")
	m := local(hir, 0, "m")
	expect_equal(facts.alias[nn.to_int()], n)?
	expect_equal(facts.alias[m.to_int()], n)?
}

test "binding to xs.first() or default aliases xs as a view" {
	hir := checked("""
		fn f(xs List[String]) Int {
			v := xs.first() or "none"
			return v.length()
		}
	""")
	flow := build(
		hir, hir.funcs[0], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	facts := analyze(flow)
	xs := local(hir, 0, "xs")
	v := local(hir, 0, "v")
	expect_equal(facts.alias[v.to_int()], xs)?
	expect_equal(facts.soft[v.to_int()], false)?
}

test "a field ten records deep in a list entry is viewed in place" {
	hir := checked("""
	type N0 {
		name String
	}
	type N1 {
		c N0
	}
	type N2 {
		c N1
	}
	type N3 {
		c N2
	}
	type N4 {
		c N3
	}
	type N5 {
		c N4
	}
	type N6 {
		c N5
	}
	type N7 {
		c N6
	}
	type N8 {
		c N7
	}
	type N9 {
		c N8
	}

	fn f(xs List[N9]) Int {
		v := xs[0].c.c.c.c.c.c.c.c.c.name
		return v.length()
	}
""")
	flow := build(
		hir, hir.funcs[0], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	facts := analyze(flow)
	xs := local(hir, 0, "xs")
	v := local(hir, 0, "v")
	expect_equal(facts.alias[v.to_int()], xs)?
}

test "zero-local function has reachable entry block and records FE_TEMP" {
	hir := checked("""
		fn use_list(xs List[Int]) Int => xs.length()

		fn run() Void {
			void use_list([1, 2, 3])
		}
	""")
	flow := build(
		hir, hir.funcs[1], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?
	expect_equal(flow.places.count(), 0)?

	facts := analyze(flow)
	expect_true(facts.reachable[0])?

	var temps = 0
	for b in flow.blocks {
		for e in b.events {
			if e.kind == FE_TEMP { temps += 1 }
		}
	}
	expect_true(temps >= 1)?
}

test "borrowed map get skips FE_TEMP while list literal and list filter emit FE_TEMP when read" {
	hir := checked("""
		fn run(m Map[String, List[Int]], xs List[String]) Int {
			a := (m.get("k") or []).length()
			b := xs.filter(s => not s.is_empty()).length()
			return a + b
		}
	""")
	flow := build(
		hir, hir.funcs[0], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	var temps = 0
	for b in flow.blocks {
		for e in b.events {
			if e.kind == FE_TEMP { temps += 1 }
		}
	}
	expect_true(temps >= 2)?
}

test "nullable wrap of a field is a view while fresh and mutable bindings own" {
	hir := checked("""
		type Row {
			name String
		}

		fn make() String => "fresh"

		fn f(r Row) Int {
			o String? := r.name
			fresh String? := make()
			var mut_o String? = r.name.clone()
			return (o or "").length() + (fresh or "").length() + (mut_o or "").length()
		}
	""")
	flow := build(
		hir, hir.funcs[1], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	facts := analyze(flow)
	r := local(hir, 1, "r")
	o := local(hir, 1, "o")
	fresh := local(hir, 1, "fresh")
	mut_o := local(hir, 1, "mut_o")
	expect_equal(facts.alias[o.to_int()], r)?
	expect_equal(facts.alias[fresh.to_int()], fresh)?
	expect_equal(facts.alias[mut_o.to_int()], mut_o)?
}

test "var-receiver bound method closure builds flow cleanly" {
	hir := checked("""
		type Counter {
			n Int
		}

		fn var Counter.bump() Int {
			self.n += 1
			return self.n
		}

		fn run() Int {
			var c = Counter(0)
			bump := c.bump
			return bump()
		}
	""")
	run_idx := (hir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(run_idx >= 0)?

	flow := build(
		hir, hir.funcs[run_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?
}

test "ok_or moves an owned nullable local so it is moved at exit" {
	hir := checked("""
		fn take_opt(move x String?) String! {
			var opt = x
			chosen := ok_or(opt, Error("missing"))?
			return ok(chosen)
		}
	""")
	flow := build(
		hir, hir.funcs[0], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	opt := local(hir, 0, "opt")
	var has_move = false
	for b in flow.blocks {
		for e in b.events {
			if e.place == opt and e.kind == FE_MOVE {
				has_move = true
			}
		}
	}
	expect_true(has_move)?
	expect_equal(state_at_exit(flow, opt), ST_MOVED)?
}

test "ok_or takes a fresh nullable without FE_TEMP and discarded ok_or emits FE_TEMP" {
	hir := checked("""
		fn make() String? => "hi"

		fn take_fresh() String! {
			return ok_or(make(), Error("missing"))
		}

		fn discard_ok_or(move opt String?) Void {
			void ok_or(opt, Error("missing"))
		}
	""")
	take_idx := (
		hir.funcs.find_index(f => f.name == "take_fresh") or 18446744073709551615
	).to_int_wrapping()
	discard_idx := (
		hir.funcs.find_index(f => f.name == "discard_ok_or") or 18446744073709551615
	).to_int_wrapping()
	expect_true(take_idx >= 0)?
	expect_true(discard_idx >= 0)?

	take_flow := build(
		hir, hir.funcs[take_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(take_flow.unhandled.length(), 0)?

	var take_temps = 0
	for b in take_flow.blocks {
		for e in b.events {
			if e.kind == FE_TEMP { take_temps += 1 }
		}
	}
	expect_equal(take_temps, 0)?

	discard_flow := build(
		hir, hir.funcs[discard_idx], cloned_of(hir), Map[UInt32, List[UInt32]](),
		HIR_NONE
	)
	expect_equal(discard_flow.unhandled.length(), 0)?

	var discard_temps = 0
	for b in discard_flow.blocks {
		for e in b.events {
			if e.kind == FE_TEMP { discard_temps += 1 }
		}
	}
	expect_equal(discard_temps, 1)?
}

test "binding a capturing closure to a local does not emit FE_TEMP" {
	hir := checked("""
		fn run() Int {
			s := "hello"
			f := () => s.length()
			return f()
		}
	""")
	run_idx := (hir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(run_idx >= 0)?

	flow := build(
		hir, hir.funcs[run_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	var temps = 0
	for b in flow.blocks {
		for e in b.events {
			if e.kind == FE_TEMP { temps += 1 }
		}
	}
	expect_equal(temps, 0)?
}

test "Map.get binding and nullable-or alias the map as views" {
	hir := checked("""
		fn run() Int {
			var m = Map[String, String]()
			m.add("k", "val")
			got := m.get("k")
			a := m.get("k") or "fb"
			return (got or "").length() + a.length()
		}
	""")
	run_idx := (hir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(run_idx >= 0)?

	flow := build(
		hir, hir.funcs[run_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	m_idx := (
		hir.funcs[run_idx].local_names.find_index(n => n == "m") or 18446744073709551615
	).to_int_wrapping()
	got_idx := (
		hir.funcs[run_idx].local_names.find_index(n => n == "got")
		or 18446744073709551615
	).to_int_wrapping()
	a_idx := (
		hir.funcs[run_idx].local_names.find_index(n => n == "a") or 18446744073709551615
	).to_int_wrapping()
	expect_true(m_idx >= 0 and got_idx >= 0 and a_idx >= 0)?

	facts := analyze(flow)
	expect_equal(facts.alias[got_idx].to_int(), m_idx)?
	expect_equal(facts.alias[a_idx].to_int(), m_idx)?
}

test "owned interface box and capturing closure populate owned_boxes and owned_closures" {
	hir := checked("""
		interface Named {
			fn label() String
		}

		type Tag {
			text String
		}

		fn Tag.label() String => self.text

		fn make_named() Named {
			return Tag("ok")
		}

		fn make_adder() fn() Int {
			prefix := "hi"
			return () => prefix.length()
		}
	""")
	expect_equal(hir.diags.length(), 0)?

	named_idx := (
		hir.funcs.find_index(f => f.name == "make_named") or 18446744073709551615
	).to_int_wrapping()
	adder_idx := (
		hir.funcs.find_index(f => f.name == "make_adder") or 18446744073709551615
	).to_int_wrapping()
	expect_true(named_idx >= 0 and adder_idx >= 0)?

	named_flow := build(
		hir, hir.funcs[named_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_true(not named_flow.owned_boxes.is_empty())?

	adder_flow := build(
		hir, hir.funcs[adder_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_true(not adder_flow.owned_closures.is_empty())?
}

test "match on a move parameter takes ownership of payload bindings at last use" {
	hir := checked("""
		fn remap(move r String!String) String!String {
			match r {
				ok(value) => return ok(value)
				error(cause) => return error(cause)
			}
		}
	""")
	flow := build(
		hir, hir.funcs[0], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	facts := analyze(flow)
	value := local(hir, 0, "value")
	cause := local(hir, 0, "cause")
	expect_equal(facts.alias[value.to_int()], value)?
	expect_equal(facts.alias[cause.to_int()], cause)?
	expect_true(not facts.taken.is_empty())?
}

test "match on a named local used after the match keeps payload as a view" {
	hir := checked("""
		fn peek(move r String!String) String!String {
			var n = 0
			match r {
				ok(s) => n = s.length()
				error(e) => n = e.length()
			}
			void n
			return r
		}
	""")
	flow := build(
		hir, hir.funcs[0], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	facts := analyze(flow)
	r := local(hir, 0, "r")
	s := local(hir, 0, "s")
	e := local(hir, 0, "e")
	expect_equal(facts.alias[s.to_int()], r)?
	expect_equal(facts.alias[e.to_int()], r)?
	expect_true(facts.taken.is_empty())?
}

test "taking a loop item from a temporary list sets item_after and copies it" {
	hir := checked("""
		fn escapes() List[List[Int]] {
			var out List[List[Int]] = []
			for d in [[1, 2], [3, 4]] {
				out.append(d)
			}
			return out
		}

		fn owned_append() List[List[Int]] {
			var out List[List[Int]] = []
			x := [1, 2]
			out.append(x)
			return out
		}
	""")
	esc_idx := (hir.funcs.find_index(f => f.name == "escapes") or 18446744073709551615).to_int_wrapping()
	expect_true(esc_idx >= 0)?

	esc_flow := build(
		hir, hir.funcs[esc_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(esc_flow.unhandled.length(), 0)?

	d := local(hir, esc_idx, "d")
	expect_true(esc_flow.item_after[d.to_int()] >= 0)?

	var copy_append = 0
	for b in esc_flow.blocks {
		for e in b.events {
			if e.kind == FE_COPY and hir.tag(e.node) == HK_LOCAL_GET {
				copy_append += 1
			}
		}
	}
	expect_equal(copy_append, 1)?

	own_idx := (
		hir.funcs.find_index(f => f.name == "owned_append") or 18446744073709551615
	).to_int_wrapping()
	expect_true(own_idx >= 0)?

	own_flow := build(
		hir, hir.funcs[own_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(own_flow.unhandled.length(), 0)?

	var own_copies = 0
	for b in own_flow.blocks {
		for e in b.events {
			if e.kind == FE_COPY { own_copies += 1 }
		}
	}
	expect_equal(own_copies, 0)?
}

test "Map.get on resource values aliases the map as a view without FE_TEMP" {
	hir := checked("""
		type Handle {
			id Int
		}

		fn move Handle.close() Void {
			void self.id
		}

		fn read_map(m Map[String, Handle], key String) Int {
			found := m.get(key)
			if found != null { return found.id }
			return 0
		}
	""")
	expect_equal(hir.diags.length(), 0)?

	read_idx := (
		hir.funcs.find_index(f => f.name == "read_map") or 18446744073709551615
	).to_int_wrapping()
	expect_true(read_idx >= 0)?

	flow := build(
		hir, hir.funcs[read_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	m := local(hir, read_idx, "m")
	found := local(hir, read_idx, "found")
	facts := analyze(flow)
	expect_equal(facts.alias[found.to_int()], m)?

	var temps = 0
	for b in flow.blocks {
		for e in b.events {
			if e.kind == FE_TEMP { temps += 1 }
		}
	}
	expect_equal(temps, 0)?
}

test "closure capturing a borrowed fn param is not marked as owned_closures" {
	hir := check_ast(parse(0, """
		extern fn take_cb(cb fn() Int) Void

		fn wrap(entry fn() Int) Void {
			take_cb(() => entry())
		}
	"""))
	expect_equal(hir.diags.length(), 0)?

	wrap_idx := (hir.funcs.find_index(f => f.name == "wrap") or 18446744073709551615).to_int_wrapping()
	expect_true(wrap_idx >= 0)?

	flow := build(
		hir, hir.funcs[wrap_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?
	expect_equal(flow.owned_closures.length(), 0)?
}

test "bound method on a fresh resource temporary owns the closure without FE_TEMP" {
	hir := check_ast(parse(0, """
		type Marker {
			id Int
			log String
		}

		fn move Marker.close() Void {
			void self.log
		}

		fn Marker.status() Int => self.id

		fn make(id Int, log String) Marker => Marker(id, log.clone())

		fn ordinary(log String) Int {
			status := make(1, log).status
			return status()
		}
	"""))
	expect_equal(hir.diags.length(), 0)?

	ord_idx := (hir.funcs.find_index(f => f.name == "ordinary") or 18446744073709551615).to_int_wrapping()
	expect_true(ord_idx >= 0)?

	flow := build(
		hir, hir.funcs[ord_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?
	expect_equal(flow.owned_closures.length(), 1)?

	var temps = 0
	for b in flow.blocks {
		for e in b.events {
			if e.kind == FE_TEMP { temps += 1 }
		}
	}
	expect_equal(temps, 0)?
}

test "returning a bound method moves the receiver before its scope close" {
	hir := check_ast(parse(0, """
		type Marker {
			id Int
			log String
		}

		fn move Marker.close() Void {
			void self.log
		}

		fn Marker.status() Int => self.id

		fn make(id Int, log String) Marker => Marker(id, log.clone())

		fn escaped(log String) fn() Int {
			value := make(4, log)
			return value.status
		}
	"""))
	expect_equal(hir.diags.length(), 0)?

	esc_idx := (hir.funcs.find_index(f => f.name == "escaped") or 18446744073709551615).to_int_wrapping()
	expect_true(esc_idx >= 0)?

	flow := build(
		hir, hir.funcs[esc_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?
	expect_equal(flow.owned_closures.length(), 1)?

	value := local(hir, esc_idx, "value")
	var move_pos = -1
	var close_pos = -1
	var idx = 0

	for b in flow.blocks {
		for e in b.events {
			if e.kind == FE_MOVE and e.place == value and move_pos < 0 {
				move_pos = idx
			}
			if e.kind == FE_END and e.place == value and close_pos < 0 {
				close_pos = idx
			}
			idx += 1
		}
	}

	expect_true(move_pos >= 0)?
	expect_true(close_pos < 0 or move_pos < close_pos)?
}

test "unviewed value-block temporary ends at statement end instead of block exit" {
	hir := checked("""
		fn make_text() String! {
			return ok("hello")
		}

		fn run() Int {
			n := make_text().get().length()
			return n
		}
	""")
	run_idx := (hir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(run_idx >= 0)?

	func := hir.funcs[run_idx]
	flow := build(hir, func, cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE)
	expect_equal(flow.unhandled.length(), 0)?

	// First statement in `run`'s body is `n := make_text().get().length()`.
	def_stmt := hir.extra[hir.lhs(func.body).to_int()]
	var temp_id Int = -1

	for i in 0..func.local_temp.length().to_int_wrapping() {
		if func.local_temp[i] {
			temp_id = i
			break
		}
	}

	expect_true(temp_id >= 0)?

	var ended_at_stmt = 0
	var ended_elsewhere = 0

	for b in flow.blocks {
		for e in b.events {
			if e.kind == FE_END and e.place.to_int() == temp_id {
				if e.node == def_stmt {
					ended_at_stmt += 1
				} else {
					ended_elsewhere += 1
				}
			}
		}
	}

	expect_equal(ended_at_stmt, 1)?
	expect_equal(ended_elsewhere, 0)?
}

test "viewed value-block temporary stays live until enclosing block exit" {
	hir := checked("""
		fn make_text() String! {
			return ok("hello")
		}

		fn run() Int {
			s := make_text().get()
			return s.length()
		}
	""")
	run_idx := (hir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(run_idx >= 0)?

	func := hir.funcs[run_idx]
	flow := build(hir, func, cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE)
	expect_equal(flow.unhandled.length(), 0)?

	def_stmt := hir.extra[hir.lhs(func.body).to_int()]
	s := local(hir, run_idx, "s")
	facts := analyze(flow)
	temp_id := facts.alias[s.to_int()]
	expect_true(temp_id != s)?

	var ended_at_stmt = 0
	for b in flow.blocks {
		for e in b.events {
			if e.kind == FE_END and e.place == temp_id and e.node == def_stmt {
				ended_at_stmt += 1
			}
		}
	}
	expect_equal(ended_at_stmt, 0)?
}

test "taking a non-copy field from a fresh struct temporary marks temp_field_moves without FE_TEMP" {
	hir := checked("""
		type Pair {
			xs List[Int]
			ys List[Int]
		}

		type Outer {
			inner Pair
			tag String
		}

		fn make_pair() Pair => Pair([1, 2], [3, 4])

		fn make_outer() Outer => Outer(make_pair(), "hi")

		fn take_direct() Int {
			xs := make_pair().xs
			return xs.length()
		}

		fn take_chained() Int {
			xs := make_outer().inner.xs
			return xs.length()
		}

		fn read_only() Int => make_pair().xs.length()
	""")
	expect_equal(hir.diags.length(), 0)?

	direct_idx := (
		hir.funcs.find_index(f => f.name == "take_direct") or 18446744073709551615
	).to_int_wrapping()
	chained_idx := (
		hir.funcs.find_index(f => f.name == "take_chained") or 18446744073709551615
	).to_int_wrapping()
	read_idx := (
		hir.funcs.find_index(f => f.name == "read_only") or 18446744073709551615
	).to_int_wrapping()
	expect_true(direct_idx >= 0 and chained_idx >= 0 and read_idx >= 0)?

	direct := build(
		hir, hir.funcs[direct_idx], cloned_of(hir), Map[UInt32, List[UInt32]](),
		HIR_NONE
	)
	expect_equal(direct.temp_field_moves.length(), 1)?

	var direct_temps = 0
	for b in direct.blocks {
		for e in b.events {
			if e.kind == FE_TEMP { direct_temps += 1 }
		}
	}
	expect_equal(direct_temps, 0)?

	chained := build(
		hir, hir.funcs[chained_idx], cloned_of(hir), Map[UInt32, List[UInt32]](),
		HIR_NONE
	)
	expect_equal(chained.temp_field_moves.length(), 2)?

	var chained_temps = 0
	for b in chained.blocks {
		for e in b.events {
			if e.kind == FE_TEMP { chained_temps += 1 }
		}
	}
	expect_equal(chained_temps, 0)?

	ro := build(
		hir, hir.funcs[read_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(ro.temp_field_moves.length(), 0)?

	var ro_temps = 0
	for b in ro.blocks {
		for e in b.events {
			if e.kind == FE_TEMP { ro_temps += 1 }
		}
	}
	expect_equal(ro_temps, 1)?
}

test "returning a narrowed optional across a scope close moves its owner instead of viewing" {
	hir := checked("""
		type Guard {
			id Int
		}

		fn Guard.close() Void {
			return
		}

		fn make_opt(b Bool) String? {
			if b { return "hello world" }
			return null
		}

		fn load(b Bool) String {
			_g := Guard(1)
			text := make_opt(b)
			if text == null { return "" }
			return text
		}
	""")
	expect_equal(hir.diags.length(), 0)?

	load_idx := (hir.funcs.find_index(f => f.name == "load") or 18446744073709551615).to_int_wrapping()
	expect_true(load_idx >= 0)?

	flow := build(
		hir, hir.funcs[load_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	text := local(hir, load_idx, "text")
	var moved_text = 0
	for b in flow.blocks {
		for e in b.events {
			if e.kind == FE_MOVE and e.place == text {
				moved_text += 1
			}
		}
	}
	expect_equal(moved_text, 1)?
}

test "nested list indexing binds as a view of the enclosing list" {
	hir := checked("""
		type Clause {
			names List[String]
		}

		type Stmt {
			clauses List[Clause]
		}

		fn inspect(stmts List[Stmt], grid List[List[String]]) Int {
			cl := stmts[0].clauses[0]
			cell := grid[0][0]
			return cl.names.length() + cell.length()
		}
	""")
	expect_equal(hir.diags.length(), 0)?

	idx := (hir.funcs.find_index(f => f.name == "inspect") or 18446744073709551615).to_int_wrapping()
	expect_true(idx >= 0)?

	flow := build(
		hir, hir.funcs[idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	facts := analyze(flow)
	stmts := local(hir, idx, "stmts")
	grid := local(hir, idx, "grid")
	cl := local(hir, idx, "cl")
	cell := local(hir, idx, "cell")
	expect_equal(facts.alias[cl.to_int()], stmts)?
	expect_equal(facts.alias[cell.to_int()], grid)?
}

test "calling a &-returning method on a field path binds as a view" {
	hir := checked("""
		type Pool {
			items List[String]
		}

		fn hold Pool.get(i Int) &String => self.items[i]

		type Doc {
			pool Pool
		}

		fn read_item(doc Doc) Int {
			s := doc.pool.get(0)
			return s.length()
		}
	""")
	expect_equal(hir.diags.length(), 0)?

	idx := (hir.funcs.find_index(f => f.name == "read_item") or 18446744073709551615).to_int_wrapping()
	expect_true(idx >= 0)?

	flow := build(
		hir, hir.funcs[idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	facts := analyze(flow)
	doc := local(hir, idx, "doc")
	s := local(hir, idx, "s")
	expect_equal(flow.places.root(facts.alias[s.to_int()]), doc)?
}

test "inline list method on struct field views the field instead of owning it" {
	hir := checked("""
		type Blk {
			insts List[Int]
		}

		fn tail_len(blk Blk) Int {
			rest := blk.insts.slice(1, blk.insts.length())
			if rest.is_ok() { return blk.insts.length() }
			return 0
		}
	""")
	expect_equal(hir.diags.length(), 0)?

	idx := (hir.funcs.find_index(f => f.name == "tail_len") or 18446744073709551615).to_int_wrapping()
	expect_true(idx >= 0)?

	flow := build(
		hir, hir.funcs[idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	facts := analyze(flow)
	blk := local(hir, idx, "blk")
	var found_slice_temp = false

	for i in 0..hir.funcs[idx].local_names.length().to_int_wrapping() {
		if hir.funcs[idx].local_names[i].starts_with("__lsl_s_") {
			found_slice_temp = true
			expect_equal(flow.places.root(facts.alias[i]), blk)?
		}
	}

	expect_true(found_slice_temp)?
}

test "promise in loop capturing non-copy loop local owns its closure" {
	hir := checked("""
		type Promise[T] {
			id Int
		}

		fn Promise[T].wait() T! => error(Error("e"))

		fn promise[T](entry fn() T!) Promise[T] => Promise(id: 0)

		fn worker(move s String) String! => ok(s)

		fn run(names List[String]) Void! {
			var tasks = List[Promise[String]]()
			for n in names {
				p := n.clone()
				tasks.append(promise(() => worker(p.clone())))
			}
			for t in tasks {
				void t.wait()?
			}
			return ok()
		}
	""")
	expect_equal(hir.diags.length(), 0)?

	idx := (hir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(idx >= 0)?

	var fn_takes = hir.funcs.map(f => f.param_names.map(_p => false))
	for i in 0..hir.funcs.length().to_int_wrapping() {
		if hir.funcs[i].name.starts_with("promise") and not fn_takes[i].is_empty() {
			fn_takes[i][0] = true
		}
	}

	flow := build(
		hir, hir.funcs[idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE,
		fn_takes: fn_takes
	)
	expect_equal(flow.unhandled.length(), 0)?
	expect_equal(flow.owned_closures.length(), 1)?
}

test "closure capturing a taken fn param is marked as owned_closures" {
	hir := check_ast(parse(0, """
		extern fn take_cb(cb fn() Int) Void

		fn wrap(entry fn() Int) Void {
			take_cb(() => entry())
		}
	"""))
	expect_equal(hir.diags.length(), 0)?

	wrap_idx := (hir.funcs.find_index(f => f.name == "wrap") or 18446744073709551615).to_int_wrapping()
	expect_true(wrap_idx >= 0)?

	take_idx := (hir.funcs.find_index(f => f.name == "take_cb") or 18446744073709551615).to_int_wrapping()
	expect_true(take_idx >= 0)?

	var fn_takes = hir.funcs.map(f => f.param_names.map(_p => false))
	fn_takes[take_idx][0] = true
	fn_takes[wrap_idx][0] = true

	flow := build(
		hir, hir.funcs[wrap_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE,
		fn_takes: fn_takes
	)
	expect_equal(flow.unhandled.length(), 0)?
	expect_equal(flow.owned_closures.length(), 1)?
}

test "loop-captured promise closure hoisted into arg block temp is owned" {
	hir := check_ast(parse(0, """
		type Promise {
			id Int
		}

		fn spawn(entry fn() String, opt Int = 0) Promise {
			return Promise(id: opt)
		}

		fn main() Void {
			wave := ["a", "b"]
			var tasks = List[Promise]()
			for p in wave {
				p_copy := p.clone()
				tasks.append(spawn(() => p_copy.clone()))
			}
		}
	"""))
	expect_equal(hir.diags.length(), 0)?

	main_idx := (hir.funcs.find_index(f => f.name == "main") or 18446744073709551615).to_int_wrapping()
	expect_true(main_idx >= 0)?

	spawn_idx := (hir.funcs.find_index(f => f.name == "spawn") or 18446744073709551615).to_int_wrapping()
	expect_true(spawn_idx >= 0)?

	var fn_takes = hir.funcs.map(f => f.param_names.map(_p => false))
	fn_takes[spawn_idx][0] = true

	flow := build(
		hir, hir.funcs[main_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE,
		fn_takes: fn_takes
	)
	expect_equal(flow.unhandled.length(), 0)?
	expect_equal(flow.owned_closures.length(), 1)?
}

test "flow_context_new and build_with_context match build across multiple functions" {
	hir := checked("""
		type Handle {
			id Int
		}

		fn move Handle.close() Void {
			return
		}

		fn consume(move text String) Int => text.length()

		fn use_handle() Int {
			h := Handle(1)
			s := "hi"
			t := s.clone()
			return h.id + consume(t)
		}

		fn main() Int => use_handle()
	""")
	expect_equal(hir.diags.length(), 0)?

	mutates := Map[UInt32, List[UInt32]]()
	fn_takes := hir.funcs.map(f => f.param_names.map(_p => false))
	ctx := flow_context_new(hir, cloned_of(hir), fn_takes)

	for func in hir.funcs {
		direct := build(
			hir, func, cloned_of(hir), mutates, HIR_NONE, fn_takes: fn_takes
		)
		shared := build_with_context(hir, func, ctx, mutates, HIR_NONE)
		expect_equal(shared.blocks.length(), direct.blocks.length())?
		expect_equal(shared.copies, direct.copies)?
		expect_equal(shared.has_close, direct.has_close)?
		expect_equal(shared.unhandled.length(), direct.unhandled.length())?
		for bi in 0..direct.blocks.length().to_int_wrapping() {
			expect_equal(
				shared.blocks[bi].events.map(e => e.kind),
				direct.blocks[bi].events.map(e => e.kind)
			)?
		}
	}
}

test "a field moved out of a narrowed name leaves its owner" {
	hir := checked("""
	type M {
		root_dir String
	}

	fn mk(n Int) M? {
		return M(root_dir: f"/a/long/path/{n}")
	}

	fn find(n Int) String {
		loaded := mk(n)
		if loaded != null {
			m := loaded
			return m.root_dir
		}
		return "none".clone()
	}
""")
	fi := 1
	flow := build(
		hir, hir.funcs[fi], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	facts := analyze(flow)
	m := local(hir, fi, "m")
	loaded := local(hir, fi, "loaded")
	expect_equal(facts.alias[m.to_int()], loaded)?
	expect_true(facts.soft[m.to_int()])?
}

test "a field moved out of a name bound by get() leaves its owner" {
	hir := checked("""
	type M {
		root_dir String
	}

	fn mk(move r String) M! {
		return ok(M(root_dir: r))
	}

	fn find(n Int) String {
		loaded := mk(f"/a/long/path/{n}")
		m := loaded.get()
		return m.root_dir
	}
""")
	fi := 1
	flow := build(
		hir, hir.funcs[fi], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	facts := analyze(flow)
	m := local(hir, fi, "m")
	loaded := local(hir, fi, "loaded")
	expect_equal(facts.alias[m.to_int()], loaded)?
	expect_true(facts.soft[m.to_int()])?
}

test "temporary list for-loop emits FE_TEMP on the iterable list" {
	hir := checked("""
		fn run(flag Bool) Void {
			s := "hello".clone()
			if flag {
				for item in [s] {
					void item.length()
				}
			}
		}
	""")
	run_idx := (hir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(run_idx >= 0)?

	flow := build(
		hir, hir.funcs[run_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	var temp_lists = 0
	for b in flow.blocks {
		for e in b.events {
			if e.kind == FE_TEMP and hir.tag(e.node) == HK_LIST_LIT {
				temp_lists += 1
			}
		}
	}
	expect_equal(temp_lists, 1)?
}

test "binding a hold interface call emits FE_TEMP on the boxed receiver" {
	hir := checked("""
		interface Source {
			hold fn items() &List[String]
		}

		type Bag {
			names List[String]
		}

		fn hold Bag.items() &List[String] {
			return self.names
		}

		fn first(hold s Source) &String {
			return s.items()[0]
		}

		fn run() Int {
			b := Bag(["a", "b"])
			s := first(b)
			return s.length()
		}
	""")
	run_idx := (hir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(run_idx >= 0)?

	flow := build(
		hir, hir.funcs[run_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	var temp_boxes = 0
	for b in flow.blocks {
		for e in b.events {
			if e.kind == FE_TEMP and hir.tag(e.node) == HK_IFACE_BOX {
				temp_boxes += 1
			}
		}
	}
	expect_equal(temp_boxes, 1)?
}

test "value-returned looking container marks owns_self while still aliasing its source" {
	hir := checked("""
		type Ref {
			name &String
		}

		fn refs(hold names List[String]) List[Ref] {
			var out = List[Ref]()
			for i in 0..names.length().to_int_wrapping() {
				out.append(Ref(names[i]))
			}
			return out
		}

		fn run() Int {
			names := ["abc", "def"]
			rs := refs(names)
			return rs[0].name.length()
		}
	""")
	run_idx := (hir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(run_idx >= 0)?

	flow := build(
		hir, hir.funcs[run_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	rs := local(hir, run_idx, "rs")
	names := local(hir, run_idx, "names")
	facts := analyze(flow)
	expect_equal(facts.alias[rs.to_int()], names)?
	expect_true(flow.owns_self.contains(rs))?
}

test "borrowed-ok Result temporary and local track err_only drops while ? consumes it" {
	hir := checked("""
		type Box {
			names List[String]
		}

		fn hold Box.pick(i Int) &String! {
			if i >= self.names.length() { return error(Error("oob")) }
			return ok(self.names[i])
		}

		fn run(b Box) Int! {
			void b.pick(7).is_error()
			r := b.pick(0)
			void r.is_error()
			s := b.pick(0)?
			return ok(s.length())
		}
	""")
	expect_equal(hir.diags.length(), 0)?

	run_idx := (hir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(run_idx >= 0)?

	flow := build(
		hir, hir.funcs[run_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	r := local(hir, run_idx, "r")
	expect_equal(flow.err_only_temps.length(), 1)?
	expect_true(flow.err_only_locals.contains(r))?
}

test "a fresh struct temporary is judged by its own close method, not by another struct's id" {
	var src = """
		type Pair {
			xs List[Int]
			ys List[Int]
		}

		fn make_pair() Pair => Pair([1, 2], [3, 4])

		fn take_direct() Int {
			xs := make_pair().xs
			return xs.length()
		}

	"""

	// Structs declared after `Pair` own a close method; one of them has the id that
	// `Pair`'s type number would have if the two were confused.
	for i in 0..130 {
		src += f"type G{i} \{\n\tn Int\n\}\nfn G{i}.close() Void \{\n\treturn\n\}\n"
	}

	hir := checked(src)
	expect_equal(hir.diags.length(), 0)?

	idx := (hir.funcs.find_index(f => f.name == "take_direct") or 18446744073709551615).to_int_wrapping()
	expect_true(idx >= 0)?

	flow := build(
		hir, hir.funcs[idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.temp_field_moves.length(), 1)?
}

test "mutable compiler temporary in a read value block is not marked copy" {
	hir := checked("""
		fn run(xs List[Int]) Void {
			void f"{xs}"
		}
	""")
	expect_equal(hir.diags.length(), 0)?

	run_idx := (hir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(run_idx >= 0)?

	func := hir.funcs[run_idx]
	flow := build(hir, func, cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE)
	expect_equal(flow.unhandled.length(), 0)?

	acc := (
		func.local_names.find_index(n => n.starts_with("__la_")) or 18446744073709551615
	).to_int_wrapping()
	expect_true(acc >= 0)?
	expect_equal(flow.copies[acc], false)?
}

test "moving a loop item of a temporary list into a call copies it" {
	hir := checked("""
		fn take(move items List[Int]) Void {
			void items.length()
		}

		fn run() Void {
			for item in [[1], [2]] {
				take(item)
			}
		}
	""")
	run_idx := (hir.funcs.find_index(f => f.name == "run") or 18446744073709551615).to_int_wrapping()
	expect_true(run_idx >= 0)?

	flow := build(
		hir, hir.funcs[run_idx], cloned_of(hir), Map[UInt32, List[UInt32]](), HIR_NONE
	)
	expect_equal(flow.unhandled.length(), 0)?

	var copied = 0
	for b in flow.blocks {
		for e in b.events {
			if e.kind == FE_COPY and hir.tag(e.node) == HK_LOCAL_GET { copied += 1 }
		}
	}
	expect_equal(copied, 1)?
}
