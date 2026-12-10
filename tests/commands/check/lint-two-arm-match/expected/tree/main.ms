fn parse(text &String) Int! {
	return ok(text.parse_int() or 0)
}

fn first(xs &List[Int]) Int {
	return match xs.first() {
		null => 0
		v => v
	}
}

fn total(text &String) Int {
	return match parse(text) {
		ok(v) => v
		error(_) => 0
	}
}

fn main() Void {
	print(first([1]))
	print(total("2"))
}
