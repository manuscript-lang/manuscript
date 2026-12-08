// conform: tags=diagnostics,numbers,tier-core
// conform: phase=check
// conform: origin=bitwise operators: only integers, one type, an Int shift count
fn main() Void {
	ratio := 1.5
	whole := 2
	small UInt8 := 3
	print(ratio & 1.0)
	print(whole & small)
	print(small << small)
	print(~ratio)
}
// expect-error: MS3000 8:17 bitwise & requires integer operands, found Float; Float, Decimal and BigInt have no bitwise operators
// expect-error: MS3001 9:17 operator operands require the same independently known type, found Int & UInt8; convert one side so both have one type (e.g. interpolate into text with f"{value}", or convert between Int and Float)
// expect-error: MS3000 10:17 the count of a '<<' shift is an Int, found UInt8; convert the count to an Int first
// expect-error: MS3000 11:11 bitwise ~ requires integer operands, found Float; Float, Decimal and BigInt have no bitwise operators
