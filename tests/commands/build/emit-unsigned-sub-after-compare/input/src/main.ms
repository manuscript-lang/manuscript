// `t - 256` follows `t < 256` being false, so it cannot go below zero: the subtraction
// carries no underflow check. `out.length() - back` keeps its check.
fn split(tokens &List[UInt], back UInt) UInt {
	var total UInt = 0

	for t in tokens {
		if t >= 256 {
			total += t - 256
		}
	}

	return total + (tokens.length() - back)
}

fn main() Void {
	print(split([1, 300, 500], 2))
}
