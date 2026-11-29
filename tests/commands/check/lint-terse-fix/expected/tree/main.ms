import (
	Bytes from "@std/bytes.ms",
	panic, print from "@std/core.ms",
)

fn empties(xs List[Int], m Map[String, Int], text String) Bool {
	if xs.is_empty() { return true }
	if not m.is_empty() { return false }

	return text.is_empty()
}

fn first(xs List[Int]) Int {
	return xs[0]
}

// ms: allow_effect std.console.write
fn counts(var m Map[String, Int], k String) Void {
	var total = 0
	total = m.get(k) or 0
	m[k.clone()] = (m.get(k) or panic("called Optional.get() on null")) + 1
	print(total)
}

fn pick(flag Bool) Int {
	return if flag { 2 } else { 1 }
}

fn done(n Int) Int {
	return n + 1
}

fn loop(xs List[Int]) Int {
	var i = 0
	var sum = 0

	while i < 10 {
		sum += i
		i += 1
	}

	for j in 0..xs.length() {
		sum += xs[j]
	}

	var out List[Int] = []
	for x in xs {
		out.append(x)
	}
	return sum
}

// ms: allow_effect std.console.write
fn sorted(var xs List[Int]) Void {
	ys := xs.sort()
	print(xs.reverse())
	print(ys)
}

// ms: allow_effect std.console.write
fn nothing() Void! {
	print("x")
	return ok()
}

fn bytes_text(b Bytes) String {
	return b.to_string()
}

fn parse(text String) Int! {
	return ok(1)
}

fn unit() Void! {
	return ok()
}

fn slices(xs List[Int]) List[Int] {
	return xs.clone().slice(1, 3).get_or([])
}

// ms: allow_effect std.console.write
fn run() Void! {
	r := parse("1")
	r.get()
	void unit()
	print(parse("2"))
	print(parse("3").get())
	return ok()
}

fn main() Void {
	print(empties([], {}, ""))
	print(slices([1]))
}
