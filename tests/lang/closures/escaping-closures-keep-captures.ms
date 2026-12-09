// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal from "@std/test/test.ms",
)

type Box {
	f fn() UInt
}

interface Sink {
	var fn put(move f fn() UInt) Void
	fn total() UInt
}

type ListSink {
	fs List[fn() UInt]
}

fn var ListSink.put(move f fn() UInt) Void {
	self.fs.append(f)
}

fn ListSink.total() UInt {
	var t UInt = 0
	for f in self.fs {
		t += f()
	}
	return t
}

fn mk(move f fn() UInt) Box {
	return Box(f: f)
}

fn c1(move text String) UInt {
	var out = text.split(",").map(
		fn(move p String) => mk(fn() UInt => return p.length())
	)
	var t UInt = 0
	for b in out {
		t += b.f()
	}
	return t
}

fn c2(text String) UInt {
	var m Map[UInt, fn() UInt] = {}
	var i UInt = 0

	for p in text.split(",").clone() {
		m[i] = fn() UInt => return p.length()
		i += 1
	}

	var t UInt = 0
	for k in m.keys() {
		t += (m.get(k) or panic("called get() on null"))()
	}
	return t
}

fn c3(text String) UInt {
	var g fn() UInt = fn() UInt => 0
	for p in text.split(",").clone() {
		g = fn() UInt => return p.length()
	}
	return g()
}

fn c4(text String) UInt {
	var b = Box(f: fn() UInt => 0)
	for p in text.split(",").clone() {
		b.f = fn() UInt => return p.length()
	}
	return b.f()
}

fn c5(text String) UInt {
	var sink = ListSink(fs: [])
	for p in text.split(",").clone() {
		sink.put(fn() UInt => return p.length())
	}
	return sink.total()
}

fn outer(move text String) fn() UInt {
	var held = text.split(",").length()
	inner := fn() UInt => return held + text.length()
	return fn() UInt => return inner()
}

fn c6(move text String) UInt {
	return outer(text)()
}

fn c7(text String) UInt {
	var fs List[fn() UInt] = []

	for p in text.split(",").clone() {
		f := fn() UInt => return p.length()
		fs.append(f)
	}

	var t UInt = 0
	for f in fs {
		t += f()
	}
	return t
}

fn maker(move text String) fn() fn() UInt {
	return fn() fn() UInt {
		n := text.length()
		return fn() UInt => return n + n
	}
}

fn c8(move text String) UInt {
	return maker(text)()()
}

fn c9(text String) (fn() UInt)? {
	var r (fn() UInt)? = null
	for p in text.split(",").clone() {
		r = fn() UInt => return p.length()
	}
	return r
}

test "closures that outlive their statement keep what they captured" {
	expect_equal(c1("x,yyyy,zz"), 7)?
	expect_equal(c2("x,yyyy,zz"), 7)?
	expect_equal(c3("x,yyyy,zz"), 2)?
	expect_equal(c4("x,yyyy,zz"), 2)?
	expect_equal(c5("x,yyyy,zz"), 7)?
	expect_equal(c6("a,b"), 5)?
	expect_equal(c7("x,yyyy,zz"), 7)?
	expect_equal(c8("abc"), 6)?
	expect_equal((c9("x,yyyy,zz") or panic("called get() on null"))(), 2)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
