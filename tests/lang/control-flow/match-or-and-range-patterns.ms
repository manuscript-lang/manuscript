// conform: tags=match,control-flow,tier-core
// conform: phase=test
import expect_equal from "@std/test/test.ms"

enum Color {
	Red
	Orange
	Yellow
	Green
	Blue
	Violet
}

enum Expr {
	Add(left, right Int)
	Sub(left, right Int)
	Mul(left, right Int)
	Neg(value Int)
	Zero
}

enum PairOp {
	Pair(a Int, b String)
	Swap(b String, a Int)
}

enum OwnedMsg {
	Text(body String)
	Tagged(tag Int, body String)
	Batch(items List[Int])
	Empty
}

interface Shape {
	fn sides() Int
}

type Triangle {
	base Int
}

fn Triangle.sides() Int => return 3

type Square {
	side Int
}

fn Square.sides() Int => return 4

type Circle {
	radius Int
}

fn Circle.sides() Int => return 0

fn classify_byte(b UInt8) String {
	return match b {
		b'0'..=b'9' => "digit"
		b'a'..=b'z' | b'A'..=b'Z' | b'_' => "ident"
		b' ' | b'\t' | b'\r' | b'\n' => "space"
		250..=255 => "high"
		_ => "other"
	}
}

fn classify_int(n Int) String {
	return match n {
		-20..-10 => "cold"
		-10..=-1 => "cool"
		0 => "zero"
		1..10 => "small"
		10 | 20 | 30 => "round"
		_ => "other"
	}
}

fn classify_u32(n UInt32) String {
	return match n {
		0..10 => "low"
		10..=20 | 100 => "mid"
		_ => "high"
	}
}

fn classify_i32(n Int32) String {
	return match n {
		-5..=5 => "near"
		_ => "far"
	}
}

fn classify_keyword(word &String) String {
	return match word {
		"fn" | "type" | "enum" => "decl"
		"if" | "else" | "match" => "branch"
		_ => "other"
	}
}

fn bool_or(flag Bool) Int {
	return match flag {
		true | false => 1
	}
}

fn color_group(c Color) String {
	return match c {
		Red | Orange | Yellow => "warm"
		Green |
		Blue |
		Violet => "cool"
	}
}

fn eval_expr(e &Expr) Int {
	return match e {
		Add(l, r) | Sub(l, r) => l + r
		Mul(_, _) | Zero => 0
		Neg(v) => -v
	}
}

fn subset_binding(e &Expr) Int {
	return match e {
		Add(x, _) | Sub(x, _) | Neg(x) => x
		Mul(_, _) | Zero => -1
	}
}

fn reordered_binding(p &PairOp) String {
	return match p {
		Pair(a, b) | Swap(b, a) => f"{a}:{b}"
	}
}

fn consume_owned_text(msg OwnedMsg) String {
	return match msg {
		Text(s) | Tagged(_, s) => s
		Batch(xs) => f"len={xs.length()}"
		Empty => "empty"
	}
}

fn borrow_owned_text(msg &OwnedMsg) Int {
	return match msg {
		Text(s) | Tagged(_, s) => s.length().to_int() or 0
		Batch(xs) => xs.length().to_int() or 0
		Empty => 0
	}
}

fn shape_group(s &Shape) String {
	return match s {
		Triangle(_) | Square(_) => "polygon"
		Circle(_) => "round"
		_ => "other"
	}
}

test "byte and integer range and or patterns" {
	expect_equal(classify_byte(b'0'), "digit")?
	expect_equal(classify_byte(b'9'), "digit")?
	expect_equal(classify_byte(b'a'), "ident")?
	expect_equal(classify_byte(b'Z'), "ident")?
	expect_equal(classify_byte(b'_'), "ident")?
	expect_equal(classify_byte(b'\n'), "space")?
	expect_equal(classify_byte(250), "high")?
	expect_equal(classify_byte(255), "high")?
	expect_equal(classify_byte(b'+'), "other")?
	expect_equal(classify_int(-20), "cold")?
	expect_equal(classify_int(-11), "cold")?
	expect_equal(classify_int(-10), "cool")?
	expect_equal(classify_int(-1), "cool")?
	expect_equal(classify_int(0), "zero")?
	expect_equal(classify_int(1), "small")?
	expect_equal(classify_int(9), "small")?
	expect_equal(classify_int(10), "round")?
	expect_equal(classify_int(20), "round")?
	expect_equal(classify_int(30), "round")?
	expect_equal(classify_int(11), "other")?
	expect_equal(classify_u32(0), "low")?
	expect_equal(classify_u32(9), "low")?
	expect_equal(classify_u32(10), "mid")?
	expect_equal(classify_u32(20), "mid")?
	expect_equal(classify_u32(100), "mid")?
	expect_equal(classify_u32(21), "high")?
	expect_equal(classify_i32(-5), "near")?
	expect_equal(classify_i32(5), "near")?
	expect_equal(classify_i32(6), "far")?
}

test "string bool and enum or patterns" {
	expect_equal(classify_keyword("fn"), "decl")?
	expect_equal(classify_keyword("enum"), "decl")?
	expect_equal(classify_keyword("match"), "branch")?
	expect_equal(classify_keyword("foo"), "other")?
	expect_equal(bool_or(true), 1)?
	expect_equal(bool_or(false), 1)?
	expect_equal(color_group(Color.Red), "warm")?
	expect_equal(color_group(Color.Yellow), "warm")?
	expect_equal(color_group(Color.Green), "cool")?
	expect_equal(color_group(Color.Violet), "cool")?
}

test "payload bindings and owned heap values across or patterns" {
	expect_equal(eval_expr(Expr.Add(left: 3, right: 4)), 7)?
	expect_equal(eval_expr(Expr.Sub(left: 10, right: 5)), 15)?
	expect_equal(eval_expr(Expr.Mul(left: 2, right: 3)), 0)?
	expect_equal(eval_expr(Expr.Zero), 0)?
	expect_equal(eval_expr(Expr.Neg(value: 9)), -9)?
	expect_equal(subset_binding(Expr.Add(left: 11, right: 99)), 11)?
	expect_equal(subset_binding(Expr.Sub(left: 22, right: 99)), 22)?
	expect_equal(subset_binding(Expr.Neg(value: 33)), 33)?
	expect_equal(subset_binding(Expr.Zero), -1)?
	expect_equal(reordered_binding(PairOp.Pair(a: 7, b: "ok")), "7:ok")?
	expect_equal(reordered_binding(PairOp.Swap(b: "hi", a: 9)), "9:hi")?

	m1 := OwnedMsg.Text(body: f"hello-{"world"}")
	m2 := OwnedMsg.Tagged(tag: 42, body: f"tag-{"payload"}")
	m3 := OwnedMsg.Batch(items: [1, 2, 3, 4])
	expect_equal(borrow_owned_text(m1), 11)?
	expect_equal(borrow_owned_text(m2), 11)?
	expect_equal(borrow_owned_text(m3), 4)?
	expect_equal(consume_owned_text(m1), "hello-world")?
	expect_equal(consume_owned_text(m2), "tag-payload")?
	expect_equal(consume_owned_text(m3), "len=4")?
	expect_equal(consume_owned_text(OwnedMsg.Empty), "empty")?
}

test "interface wildcard or pattern" {
	tri Shape := Triangle(base: 3)
	sq Shape := Square(side: 4)
	ci Shape := Circle(radius: 5)
	expect_equal(shape_group(tri), "polygon")?
	expect_equal(shape_group(sq), "polygon")?
	expect_equal(shape_group(ci), "round")?
}
