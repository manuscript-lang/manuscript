type Color { }

enum Shape {
	Circle(r Int)
	Wrapped(c Int)
	Plain(i Inner)
}

enum Inner {
	Small
	Big
}

fn area(s Shape) Int {
	return match s {
		Circle(Shape) => Shape
		Wrapped(Color) => Color
		Plain(Big) => if Big == Inner.Small { 4 } else { 5 }
	}
}

