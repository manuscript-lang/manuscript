// Natural `UInt` loops keep every list read unchecked: the range analysis proves each
// index in bounds (`cmake/UIntBounds.cmake` fails on any surviving `bounds.chk` in the
// optimized MIR).
import (
	Bytes from "@std/bytes.ms",
	arguments from "@std/os/env.ms",
)

// Counting up against the length.
fn sum_up(xs &List[UInt]) UInt {
	var i UInt = 0
	var total UInt = 0

	while i < xs.length() {
		total += xs[i]
		i += 1
	}

	return total
}

// A stride that is guarded by `i + 4 <= n`.
fn sum_quads(xs &List[UInt]) UInt {
	n := xs.length()
	var i UInt = 0
	var total UInt = 0

	while i + 4 <= n {
		total += xs[i] + xs[i + 1] + xs[i + 2] + xs[i + 3]
		i += 4
	}

	return total
}

// The first element, after an emptiness guard.
fn first_byte(hold data &Bytes) UInt {
	if data.length() == 0 { return 0 }
	return data[0].to_uint64()
}

// Counting down to zero.
fn sum_down(xs &List[UInt]) UInt {
	var i = xs.length()
	var total UInt = 0

	while i > 0 {
		total += xs[i - 1]
		i -= 1
	}

	return total
}

fn main() Void {
	xs := arguments().length()
	one UInt := 1
	data List[UInt] := [one, 2, 3, 4, 5, 6, 7, 8].repeated(xs + 1)
	print(
		sum_up(data) + sum_quads(data) + sum_down(data) + first_byte(
			"abc".to_bytes()
		)
	)
}
