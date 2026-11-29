// conform: tags=control-flow,match,parser,tier-core
// conform: phase=run
// conform: origin=bug bash: `pattern => if c { a } else { b }` was parsed as an if statement and rejected
enum Op {
	add(n Int)
	neg
}

fn apply(x Int, op Op) Int {
	return match op {
		add(n) => if n > 100 { x } else if n < 0 { 0 } else { x + n }
		neg => -x
	}
}

fn show(op Op) Void {
	match op {
		add(n) => if n > 1 { print("big") }
		neg => if true { print("neg") } else { print("pos") }
	}
}

fn main() Void {
	print(apply(1, Op.add(2)))
	print(apply(1, Op.add(200)))
	print(apply(1, Op.add(-5)))
	print(apply(1, Op.neg))
	show(Op.add(5))
	show(Op.neg)
}
// expect-exit: 0
// expect-stdout: 3
// expect-stdout: 1
// expect-stdout: 0
// expect-stdout: -1
// expect-stdout: big
// expect-stdout: neg
