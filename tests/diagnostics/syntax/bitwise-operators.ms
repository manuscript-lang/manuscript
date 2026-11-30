// conform: tags=diagnostics
// conform: phase=check
fn main() Void {
	print(6 & 3)
	print(6 | 3)
	print(6 ^ 3)
	print(8 >> 1)
	print(1 << 4)
	print(~1)
}
// expect-error: MS1000 4:13-4:14 '&' is not an operator; write 'and' for logical and; there are no bitwise operators; call bit_and, bit_or, bit_xor, bit_not, shift_left or shift_right from @std/math/math.ms
// expect-error: MS1000 5:15-5:16 a pipe step is a function name, a call without its first argument, or a '.method' step; write x | f, x | f(a: 1), or x | .method(a: 1), found number 3; there are no bitwise operators; call bit_and, bit_or, bit_xor, bit_not, shift_left or shift_right from @std/math/math.ms
// expect-error: MS1000 6:13-6:14 unexpected source character '^'; there are no bitwise operators; call bit_and, bit_or, bit_xor, bit_not, shift_left or shift_right from @std/math/math.ms
// expect-error: MS1000 7:14-7:15 expected an expression, found '>'; there are no bitwise operators; call bit_and, bit_or, bit_xor, bit_not, shift_left or shift_right from @std/math/math.ms
// expect-error: MS1000 8:14-8:15 expected an expression, found '<'; there are no bitwise operators; call bit_and, bit_or, bit_xor, bit_not, shift_left or shift_right from @std/math/math.ms
// expect-error: MS1000 9:11-9:12 unexpected source character '~'; there are no bitwise operators; call bit_and, bit_or, bit_xor, bit_not, shift_left or shift_right from @std/math/math.ms
