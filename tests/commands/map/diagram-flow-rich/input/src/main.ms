import (
	promise from "@std/concurrency/promise.ms",
)

type Failure {
	why String
}

fn read(n Int) Int!Failure {
	if n < 0 {
		return error(Failure(why: "neg"))
	}
	return ok(n)
}

fn work() Int! {
	return ok(1)
}

fn main() Int!Failure {
	var xs = List[Int]()
	xs.append(1)
	total := read(2)?
	print(f"{total}")
	for x in xs {
		if x > 1 {
			break
		}
		total2 := read(x)?
		print(f"{total2}")
	}
	p := promise(work)
	v := p.wait().get_or(0)
	f := () => read(3)
	void f()
	r := match read(4) {
		ok(a) => a
		error(_e) => 0
	}
	return ok(v + r)
}
