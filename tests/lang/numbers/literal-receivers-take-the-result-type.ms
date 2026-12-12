// conform: tags=numbers,types,tier-core
// conform: phase=run
// conform: origin=A literal receiver takes the type the call needs when the method returns the receiver's own type
fn zero_bytes(count UInt) List[UInt8] {
	return [0].repeated(count)
}

fn count(bytes &List[UInt8]) UInt {
	return bytes.length()
}

fn main() Void {
	var words List[UInt] = [7].repeated(3)
	words[0] = 18446744073709551615

	var small UInt8 = 250.max(3)
	small += 5

	flipped List[UInt8]? := [1, 2].reversed()
	big UInt := 18446744073709551615.min(9)
	empty List[UInt8] := [].repeated(3)
	print(
		f"{zero_bytes(2)} {words} {small} {flipped or []} {big} {empty} {count([0].repeated(4))}"
	)
}
// expect-exit: 0
// expect-stdout: [0, 0] [18446744073709551615, 7, 7] 255 [2, 1] 9 [] 4
