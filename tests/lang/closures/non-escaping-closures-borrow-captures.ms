// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal from "@std/test/test.ms",
)

// A closure that does not outlive its maker reads what it captures in place; one that
// is returned or stored owns a copy and keeps the value it was made with.
type Matrix {
	data List[UInt]
	label String
}

fn total(m &Matrix, f fn(UInt) UInt) UInt {
	var sum UInt = 0
	for x in m.data {
		sum += f(x)
	}
	return sum
}

fn scaled(m &Matrix) UInt {
	return total(m, x => x + m.data.length())
}

fn nested(m &Matrix, names &List[String]) UInt {
	outer := fn(x UInt) UInt {
		inner := fn(y UInt) UInt {
			return y + m.data.length() + names.length()
		}
		return inner(x)
	}

	return total(m, outer)
}

fn push(var out &List[UInt], n UInt) Void {
	out.append(n)
}

fn each(f fn(UInt) Void) Void {
	f(1)
	f(2)
	f(3)
}

fn collect() List[UInt] {
	var out List[UInt] = []
	each(i => push(out, i))
	return out
}

fn make_reader() fn() UInt {
	var tags = ["a"]
	tags.append("b")
	return () => tags.length()
}

type Box {
	f fn() UInt
}

fn lit(text &String) UInt {
	var t UInt = 0

	for p in text.split(",").clone() {
		fs := [fn() UInt => return p.length()]
		t += fs[0]()
	}

	return t
}

fn keep_rec(text &String) List[Box] {
	var out List[Box] = []
	for p in text.split(",").clone() {
		out.append(Box(f: fn() UInt => return p.length()))
	}
	return out
}

fn keep_map(text &String) UInt {
	var m Map[UInt, fn() UInt] = {}
	var i UInt = 0

	for p in text.split(",").clone() {
		m.add(i, fn() UInt => return p.length())
		i += 1
	}

	var t UInt = 0
	for k in m.keys() {
		t += (m.get(k) or panic("called get() on null"))()
	}
	return t
}

fn keep_opt(text &String) UInt {
	var os List[(fn() UInt)?] = []
	for p in text.split(",").clone() {
		os.append((fn() UInt => return p.length()))
	}

	var t UInt = 0
	for o in os {
		t += (o or panic("called get() on null"))()
	}
	return t
}

fn store(var fs &List[fn() UInt], move f fn() UInt) Void {
	fs.append(f)
}

fn keep_user(text &String) UInt {
	var fs List[fn() UInt] = []
	for p in text.split(",").clone() {
		store(fs, fn() UInt => return p.length())
	}

	var t UInt = 0
	for f in fs {
		t += f()
	}
	return t
}

fn stored_total(text &String) UInt {
	var t = lit(text)
	for b in keep_rec(text) {
		t += b.f()
	}
	return t + keep_map(text) + keep_opt(text) + keep_user(text)
}

test "closure stored by a call keeps what it captured" {
	expect_equal(stored_total("x,yyyy,zz"), 35)?
}

test "non-escaping closure reads its capture" {
	m := Matrix(data: [1, 2, 3], label: "m")
	expect_equal(scaled(m), 15)?
	expect_equal(nested(m, ["x", "y"]), 21)?
}

test "closure made in a loop sees each iteration" {
	var results List[UInt] = []
	i_list List[UInt] := [1, 2, 3]

	for i in i_list {
		var names List[String] = []
		for unused in 0..i {
			names.append("n")
		}

		count := () => names.length()
		results.append(count())
	}

	expect_equal(results, [1, 2, 3])?
}

test "closure passes a captured var on without copying" {
	expect_equal(collect(), [1, 2, 3])?
}

test "escaping closure keeps its own value" {
	read := make_reader()
	expect_equal(read(), 2)?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
