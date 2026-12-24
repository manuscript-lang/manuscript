type Limit {
	xs List[UInt]
}

// ms: allow_effect std.console.write
fn Limit.length() UInt {
	print("bound")
	return self.xs.length()
}

fn main() Void {
	limit := Limit([1, 2, 3])
	var a = List[UInt]()
	for i in 0..limit.length() {
		x := i + 1
		a.append(x)
	}

	var b = List[UInt]()
	for i in 0..b.length() {
		x := i + 1
		b.append(x)
	}

	var c = List[UInt](reserve: limit.xs.length())
	for i in 0..(limit).xs.length() {
		x := i + 1
		c.append(x)
	}
	print(f"{a} {b} {c}")
}
