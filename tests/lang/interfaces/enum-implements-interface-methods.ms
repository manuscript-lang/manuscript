// conform: tags=interfaces,enums,tier-core
// conform: phase=run
interface Shape {
	fn area() Int
	fn scaled(by Int) Int
}

enum Sign {
	Plus(n Int)
	Minus(n Int)
}

fn Sign.area() Int {
	match self {
		Plus(n) => return n
		Minus(n) => return 0 - n
	}
}

fn Sign.scaled(by Int) Int {
	return self.area() * by
}

// An enum passed as an interface runs its own methods.
fn through(shape Shape) Int {
	return shape.scaled(by: 2)
}

fn main() Void {
	print(through(shape: Plus(n: 5)))
	print(through(shape: Minus(n: 4)))
}
