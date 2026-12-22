// conform: tags=ownership,tier-core
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn pick_arm_view(flag Bool, fallback &String) String {
	s := match flag {
		true => {
			tmp := "  " + "a".repeat(32) + "  "
			tmp.trim()
		}
		false => fallback
	}

	return s.clone()
}

fn pick_two_arm_views(flag Bool) String {
	s := match flag {
		true => {
			a := "  " + "x".repeat(32) + "  "
			a.trim()
		}
		false => {
			b := "  " + "y".repeat(32) + "  "
			b.trim()
		}
	}

	return s.clone()
}

fn consume_str(x String) UInt {
	return x.length()
}

fn check_hold_native(hold s &String) &String {
	tmp := s.repeat(40)
	if tmp.length() > 0 { return s }

	return s
}

enum Node {
	End
	Leaf(label String)
	Cons(head String, tail Node)
}

fn pop_node(n Node) String {
	return match n {
		Node.End => ""
		Node.Leaf(label) => label
		Node.Cons(head, _) => head
	}
}

fn consume_node_arm(n Node) UInt {
	var len UInt = 0
	match n {
		Node.End => { len = 0 }
		Node.Leaf(label) => { len = label.length() }
		Node.Cons(head, _) => { len = consume_str(head) }
	}
	return len
}

enum Expr {
	Leaf(text String)
	Wrap(label String, inner Expr)
}

fn unwrap_expr(hold e &Expr) &Expr {
	return match e {
		Expr.Wrap(_, inner) => inner
		Expr.Leaf(_) => e
	}
}

test "match arm views clone before arm owner drops without UAF or leak" {
	expect_equal(pick_arm_view(true, "ok"), "a".repeat(32))?
	expect_equal(pick_arm_view(false, "ok"), "ok")?
	expect_equal(pick_two_arm_views(true), "x".repeat(32))?
	expect_equal(pick_two_arm_views(false), "y".repeat(32))?
}

test "split sep and map.entries loops fall back safely when closure mutates captured var" {
	var sep = "||".repeat(16)
	clobber_sep := fn() Void { sep = "!" }
	src := "left" + sep + "right"
	var sparts = List[String]()

	for part in src.split(sep) {
		clobber_sep()
		sparts.append(part.clone())
	}

	expect_equal(sparts.length(), 2)?
	expect_equal(sparts[0], "left")?
	expect_equal(sparts[1], "right")?

	var m = Map[String, Int]()
	m.add("k1".repeat(16), 1)
	m.add("k2".repeat(16), 2)

	clobber_m := fn() Void { m.clear() }
	var total = 0

	for entry in m.entries() {
		clobber_m()
		total += entry.value
	}

	expect_equal(total, 3)?
}

fn borrow_str(hold s &String) &String {
	return s
}

test "copy-elim and strfuse preserve live string borrows and view_bytes" {
	s := "a".repeat(40)
	v := borrow_str(s)
	expect_equal(consume_str(s.clone()), 40)?
	expect_equal(v, "a".repeat(40))?

	s2 := "b".repeat(40)
	v2 := borrow_str(s2)
	t := s2 + v2
	expect_equal(t, "b".repeat(80))?

	s3 := "c".repeat(40)
	vb := s3.view_bytes()
	expect_equal(consume_str(s3.clone()), 40)?
	expect_equal(vb[0], b'c')?
}

test "partial move out of recursive multi-field enum releases box cleanly" {
	n := Node.Cons("a".repeat(40), Node.Cons("b".repeat(40), Node.End))
	expect_equal(pop_node(n), "a".repeat(40))?
	expect_equal(pop_node(Node.End), "")?
	expect_equal(pop_node(Node.Leaf("z".repeat(40))), "z".repeat(40))?

	temp_head := match Node.Cons("t".repeat(40), Node.Leaf("u".repeat(40))) {
		Node.End => ""
		Node.Leaf(label) => label
		Node.Cons(head, _) => head
	}
	expect_equal(temp_head, "t".repeat(40))?

	expect_equal(consume_node_arm(Node.End), 0)?
	expect_equal(consume_node_arm(Node.Leaf("l".repeat(30))), 30)?
	expect_equal(consume_node_arm(Node.Cons("m".repeat(35), Node.Leaf("n".repeat(35)))), 35)?
}

test "owned native String call inside hold function does not leak" {
	s := "ab"
	expect_equal(check_hold_native(s), "ab")?
}

test "promoted hold does not leak outer recursive enum wrapper" {
	x := unwrap_expr(Expr.Wrap("a".repeat(40), Expr.Leaf("b".repeat(40))))

	match x {
		Expr.Leaf(t) => expect_equal(t, "b".repeat(40))?
		Expr.Wrap(l, _) => expect_equal(l, "unexpected")?
	}
}
// expect-exit: 0
// expect-tests: passed=6 failed=0
