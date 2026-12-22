// conform: tags=diagnostics
// conform: phase=check
interface Named {
	fn name() String
}

type Rock {
	id Int
}

enum Color {
	Red
	Blue
}

fn Color.make() Color {
	return Self(1)
}

fn greet[T Named](x T) String {
	return x.name()
}

fn transmute[T](xs List[T]) List[Int] {
	return xs
}

fn match_list[T](xs List[T]) Int {
	return match xs {
		_ => 1
	}
}

export fn main() Void {
	x Int := fn() Int {
		return 1
	}
	f := greet[Rock]
	g fn(Rock) String := greet
	m := match 1 {
		"hello" => 10
		_ => 30
	}

	fn helper(n Int = "hello") Int {
		return n
	}

	fn self_ref(n Int = n) Int {
		return n
	}
	void x
	void f
	void g
	void m
	void helper()
	void self_ref()
}
