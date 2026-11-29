import given, prove, require from "@std/test/verify.ms"

type Counter {
	n Int
}

fn Counter.invariant() Bool {
	return self.n >= 0 and self.n <= 1000000
}

fn Counter.transition(next Counter) Bool {
	return next.n >= self.n
}

fn var Counter.inc(delta Int) Void {
	require(delta >= 0 and delta <= 1000000 - self.n)
	self.n += delta
}

enum Color {
	Red
	Green
	Blue
}

fn color_score(c Color) Int {
	var out = 0

	match c {
		Color.Red => {
			out = 10
		}
		Color.Green => {
			out = 20
		}
		Color.Blue => {
			out = 30
		}
	}

	return out
}

fn safe_div(a, b Int) Int! {
	if b == 0 {
		return error(Error("div0"))
	}
	return ok(a / b)
}

fn sum_up_to(n Int) Int {
	var i = 0
	var total = 0

	while i < n {
		total += i
		i += 1
	}

	return total
}

verify "scalars, strings, floats, and constructors" {
	x := given[Int]()
	require(x < 1000)
	var y = x
	y += 1
	prove(y == x + 1)
	prove(-7 / 2 == -3)
	prove(-7 % 2 == -1)

	u := given[UInt8]()
	prove(u >= 0 and u <= 255)
	prove("a" + "b" == "ab")
	prove("aaa" < "zzz")
	prove("é" != "ü")
	prove("é".length() == 2)
	prove("é" > "z")

	msg := f"n={42}"
	prove(msg == "n=42")
	prove(msg.starts_with("n="))
	prove(msg.contains("42"))
	prove(msg.length() == 4)
	prove(1.5 + 2.5 == 4.0)

	c := Counter(n: 5)
	prove(c.n == 5)
}

verify "loops, collections, match, and results" {
	prove(sum_up_to(4) == 6)

	var rsum = 0
	for i in 0..4 {
		rsum += i
	}
	prove(rsum == 6)

	var xs = [1, 2]
	xs.append(3)
	prove(xs.length() == 3)
	prove(xs[2] == 3)
	prove(xs.contains(2))

	var lsum = 0
	for item in xs {
		lsum += item
	}
	prove(lsum == 6)

	var m = {"a": 1}
	m["b"] = 2
	m["a"] = 10
	prove(m.contains("a"))
	prove(m.contains("b"))
	prove(m.get_or("b", 0) == 2)
	prove(m.length() == 2)

	ks := m.keys()
	prove(ks.length() == 2)
	prove(ks[0] == "a")
	prove(ks[1] == "b")

	vs := m.values()
	prove(vs[0] == 10)
	prove(vs[1] == 2)

	evens := [2, 4, 6]
	prove(evens.all(fn(v Int) Bool => v % 2 == 0))
	prove(evens.any(fn(v Int) Bool => v > 5))

	var s = Set[Int]()
	s.add(10)
	s.add(20)
	prove(s.contains(10))
	prove(s.length() == 2)

	col := given[Color]()
	score := color_score(col)
	prove(score >= 10 and score <= 30)

	res := safe_div(10, 2)

	if v := res {
		prove(v == 5)
	} else {
		prove(false)
	}
}

fn main() Void {
	return
}
