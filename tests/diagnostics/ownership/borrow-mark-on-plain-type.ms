// conform: tags=ownership,tier-core
// conform: phase=check
// A `&` on a parameter whose type copies has nothing to borrow, in a function, an
// interface operation and a function type alike, for a scalar and for an enum whose
// payloads copy.
enum Kind {
	Small
	Large
}

interface Sized {
	fn weigh(kind &Kind) Int
}

type Scale = fn(&Int) Int

fn scale(cb fn(&Kind) Int, count &Int) Int {
	return count
}

fn main() Void {
	print("x")
}
