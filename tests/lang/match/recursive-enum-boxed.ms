// conform: tags=match,enums,tier-core
// conform: phase=run
// conform: origin=self-host-recursive-enums
enum Tree {
	Leaf
	Node(left, right Tree, value Int)
}

enum Expr {
	Num(n Int)
	Add(l, r Expr)
	Mul(l, r Expr)
}

fn build(depth Int) Tree {
	if depth == 0 { return Tree.Leaf }
	return Tree.Node(build(depth - 1), build(depth - 1), depth)
}

fn total(t Tree) Int {
	return match t {
		Leaf => 0
		Node(l, r, v) => total(l) + total(r) + v
	}
}

fn eval(e Expr) Int {
	return match e {
		Num(n) => n
		Add(l, r) => eval(l) + eval(r)
		Mul(l, r) => eval(l) * eval(r)
	}
}

fn main() Void! {
	print(f"{total(build(10))}")
	print(f"{eval(Expr.Add(Expr.Num(2), Expr.Mul(Expr.Num(3), Expr.Num(4))))}")
}
// expect-exit: 0
// expect-stdout: 2036
// expect-stdout: 14
