// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn store(var fs &List[fn() UInt], move f fn() UInt) Void {
	fs.append(f)
}

fn relay(var fs &List[fn() UInt], move f fn() UInt) Void {
	store(fs, f)
}

fn deep(var fs &List[fn() UInt], move f fn() UInt, n UInt) Void {
	if n == 0 {
		relay(fs, f)
		return
	}

	deep(fs, f, n - 1)
}

fn keep[T](var xs &List[T], x T) Void {
	xs.append(x)
}

fn sum(fs &List[fn() UInt]) UInt {
	var t UInt = 0
	for f in fs {
		t += f()
	}
	return t
}

fn d1(text &String) UInt {
	var fs List[fn() UInt] = []
	for p in text.split(",").clone() {
		relay(fs, fn() UInt => return p.length())
	}
	return sum(fs)
}

fn d2(text &String) UInt {
	var fs List[fn() UInt] = []
	for p in text.split(",").clone() {
		deep(fs, fn() UInt => return p.length(), 3)
	}
	return sum(fs)
}

fn d3(text &String) UInt {
	var fs List[fn() UInt] = []
	for p in text.split(",").clone() {
		keep(fs, fn() UInt => return p.length())
	}
	return sum(fs)
}

fn d4(text &String) UInt {
	var fs List[fn() UInt] = []
	var i UInt = 0

	for p in text.split(",").clone() {
		n := p.length()
		at := i
		g := fn() UInt => return n + at
		relay(fs, g)
		i += 1
	}

	return sum(fs)
}

fn d5(text &String) UInt {
	var fs List[fn() UInt] = []

	for p in text.split(",").clone() {
		g := fn() UInt => return p.length()
		h := fn() UInt => return g() + 1
		relay(fs, h)
	}

	return sum(fs)
}

test "a closure stored through helper functions owns its captures" {
	expect_equal(d1("x,yyyy,zz"), 7)?
	expect_equal(d2("x,yyyy,zz"), 7)?
	expect_equal(d3("x,yyyy,zz"), 7)?
	expect_equal(d4("x,yyyy,zz"), 10)?
	expect_equal(d5("x,yyyy,zz"), 10)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
