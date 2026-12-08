// conform: tags=numbers,types,tier-core
// conform: phase=check
// An unsigned value is never negative, so `x < 0` and `x >= 0` are dead checks; a
// countdown `while i >= 0` never ends.
fn main() Void {
	var i UInt = 3
	var b UInt8 = 1
	if i < 0 { print("never") }
	while i >= 0 { i -= 1 }
	if b >= 0 { print("always") }
	if i <= 0 { print("fine: zero is reachable") }
	if i > 0 { print("fine") }

	n := 3
	if n < 0 { print("fine: signed") }
}
// expect-error: MS3000 8:10 comparing UInt64 with 0 is always false; an unsigned value is never negative, so remove the check
// expect-error: MS3000 9:13 comparing UInt64 with 0 is always true; an unsigned value is never negative; a countdown loop needs `while i > 0 { i -= 1 ... }`
// expect-error: MS3000 10:10 comparing UInt8 with 0 is always true; an unsigned value is never negative; a countdown loop needs `while i > 0 { i -= 1 ... }`
