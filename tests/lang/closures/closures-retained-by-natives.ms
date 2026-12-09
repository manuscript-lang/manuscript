// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

type Box {
	f fn() String
}

fn churn(n UInt) UInt {
	var t UInt = 0

	for i in 0..n {
		z := f"junk{i}" + "padding padding padding"
		t += z.length()
	}

	return t
}

fn dflt(move s String, move o (fn() String)?) fn() String {
	return o or (() => s + "d")
}

fn mk(move s String, move o (fn() String)?) Box {
	h := o or (() => s + "x")
	return Box(f: h)
}

fn mk2(m Map[UInt, fn() String], move s String) List[fn() String] {
	var out = List[fn() String]()
	if m.get(7) == null { out.append(() => s + "y") }
	return out
}

fn inc(x UInt) UInt => x + 1

fn build(move r fn(UInt) UInt) List[fn(UInt) UInt] {
	var out = List[fn(UInt) UInt]()

	// A stored function value has one owner: each closure a callback appends is its
	// own, and `r` moves into the list at its last use.
	[1, 2].for_each(i => out.append(x => x + (i.to_uint64() or 0)))
	out.append(r)
	return out
}

test "closures kept by natives own their captures" {
	expect_equal(dflt("a", null)(), "ad")?

	b := mk("hello" + "world", null)
	c := churn(100)
	m := Map[UInt, fn() String]()
	l := mk2(m, "abc" + "def")
	c2 := churn(100)
	expect_equal(b.f() + l[0](), "helloworldxabcdefy")?
	expect_equal(c + c2 > 0, true)?

	fs := build(inc)
	expect_equal(fs.length(), 3)?
	expect_equal(fs[2](1), 2)?
}

fn keep(move r fn(UInt) UInt) List[fn(UInt) UInt] {
	var out = List[fn(UInt) UInt]()
	out.append(r)
	return out
}

test "an escaping closure takes an explicit clone of a value that is used again" {
	var a = [1, 2, 3]
	snapshot := a.clone()
	b := keep(x => x + snapshot.length())
	a.append(4)
	expect_equal(b[0](1), 4)?
	expect_equal(a.length(), 4)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
