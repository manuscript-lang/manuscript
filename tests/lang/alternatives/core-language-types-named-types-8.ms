// conform: tags=alternatives,control-flow,faults,match,modules,records,stdlib-faults,testing,tier-stdlib
// conform: phase=test
// conform: origin=documentation/core-language/types/named-types.md:99
import panic from "@std/core.ms"

enum Expr {
	Num(value Int)
	Add(left Expr, right Expr)
}

fn evaluate(expr &Expr) Int {
	match expr {
		Num(value) => return value
		Add(left, right) => return evaluate(left) + evaluate(right)
	}
}

test "recursive expression" {
	expr := Expr.Add(Expr.Num(1), Expr.Num(2))
	if evaluate(expr) != 3 {
		panic("unexpected expression value")
	}
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
