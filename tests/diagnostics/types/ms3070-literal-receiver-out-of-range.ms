// conform: tags=numbers,types
// conform: phase=check
// conform: origin=A literal receiver that takes the call's result type still checks each value's range
export fn main() Int {
	bytes List[UInt8] := [300].repeated(2)
	return bytes.length().to_int() or 0
}
// expect-error: MS3070 5:27 literal 300 is out of range for UInt8; use a value between 0 and 255
