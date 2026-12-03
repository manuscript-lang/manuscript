interface Shape {
	fn area() Int
}

type Sq {
	s Int
}

type Rect {
	w Int
	h Int
}

fn Sq.area() Int {
	return self.s * self.s
}

fn Rect.area() Int {
	return self.w * self.h
}

fn dispatch(n Int) Int {
	shapes List[Shape] := [Sq(3), Rect(2, 5), Sq(7)]
	var total = 0
	var i = 0

	while i < n {
		total += shapes[i % 3].area()
		i += 1
	}

	return total
}

fn main() Int {
	print(dispatch(100000000))
	return 0
}
