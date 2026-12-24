// conform: tags=ownership,tier-core
// conform: phase=check
type Pair {
	a String
	b String
}

fn borrow_a(hold p &Pair) &String => p.a

fn partial_move_under_borrow() Void {
	p := Pair(a: "hello", b: "world")
	r := borrow_a(p)
	xs := [p.a]
	print(f"{r}-{xs.length()}")
}

fn immutable_move_under_borrow() Void {
	p := Pair(a: "hello", b: "world")
	r := borrow_a(p)
	if true {
		x := p
		print(x.b)
	}
	print(r)
}

fn main() Void {
	partial_move_under_borrow()
	immutable_move_under_borrow()
}
