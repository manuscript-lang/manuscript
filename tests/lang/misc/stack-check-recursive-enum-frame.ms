// conform: tags=control-flow,tier-io
// conform: phase=run
// A function whose frame holds a recursive enum, with two recursive fields, builds in
// bounded time: the stack check's frame bound counts the enum once, not once per level.
enum Expr {
	Num(value Int)
	Add(left, right Expr)
	Mul(left, right Expr)
}

fn build(depth Int) Expr {
	if depth == 0 { return Num(1) }
	return Add(build(depth - 1), Mul(build(depth - 1), Num(depth)))
}

fn eval(e &Expr) Int {
	return match e {
		Num(value) => value
		Add(left, right) => eval(left) + eval(right)
		Mul(left, right) => eval(left) * eval(right)
	}
}

fn main() Int {
	print(f"{eval(build(10))}")
	return 0
}
