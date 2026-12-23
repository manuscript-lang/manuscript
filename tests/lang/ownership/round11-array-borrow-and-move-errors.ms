// conform: tags=ownership,tier-core
// conform: phase=check
// Regression tests: Array[T, N] a[i] = v must enforce borrow freeze and move ownership.

type Token {
	id Int
}

fn move Token.close() Void! {
	return ok()
}

fn first_elem(hold a &Array[List[Int], 2]) &List[Int] => a[0]

fn bad_borrow_freeze() UInt {
	var a Array[List[Int], 2] = [[10, 20, 30], [40]]
	r := first_elem(a)
	a[0] = []
	return r.length()
}

fn bad_double_move() Void {
	var a Array[Token, 2] = [Token(id: 1), Token(id: 2)]
	tok := Token(id: 3)
	a[0] = tok
	a[1] = tok
}

fn bad_borrowed_move(tok &Token) Void {
	var a Array[Token, 2] = [Token(id: 1), Token(id: 2)]
	a[0] = tok
}
