// conform: tags=interfaces,tier-core
// conform: phase=run
// conform: origin=vtable slots for small, large, mutating, and parameterized methods all dispatch correctly
import print from "@std/core.ms"

interface Shape {
	fn area() Int
	fn scaled(k Int) Int
	var fn grow(by Int) Int
}

type Sq {
	s Int
}

type Rect {
	w, h Int
}

fn Sq.area() Int => self.s * self.s

fn Sq.scaled(k Int) Int => self.s * k

fn var Sq.grow(by Int) Int {
	self.s += by
	return self.s
}

fn Rect.area() Int {
	var total = 0
	var i = 0

	while i < self.h {
		var j = 0

		while j < self.w {
			total += 1
			j += 1
		}

		i += 1
	}

	return total
}

fn Rect.scaled(k Int) Int => self.w * self.h * k

fn var Rect.grow(by Int) Int {
	self.w += by
	return self.w
}

fn main() Int {
	var shapes List[Shape] = [Sq(3), Rect(2, 5), Sq(7)]
	var total = 0

	for round in 0..4 {
		for i in 0..shapes.length() {
			total += shapes[i].area() + shapes[i].scaled(round)
			total += shapes[i].grow(1)
		}
	}

	print(total)
	return 0
}
