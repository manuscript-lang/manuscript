// conform: tags=types,tier-core
// conform: phase=run
import expect_fault from "@std/test/test.ms"

interface Consumer[T] {
	fn accept(x T) Void
}

type IntConsumer {}

fn IntConsumer.accept(x Int) Void {
	print(x)
}

type Box[T] {
	value T
}

fn move Box[T].feed[C Consumer[T]](c C) Void {
	c.accept(self.value)
}

HALF_MAX UInt64 := 18446744073709551615 / 2
SHIFT_MAX UInt64 := 18446744073709551615 >> 1
REM_MAX UInt64 := 18446744073709551615 % 10
INV_BYTE UInt8 := ~255
A_BYTE UInt8 := 200
OVER_BYTE UInt8 := A_BYTE + A_BYTE

fn read_over() Void {
	void OVER_BYTE
}

fn main() Void {
	b := Box(value: 42)
	b.feed(IntConsumer())
	print(HALF_MAX)
	print(SHIFT_MAX)
	print(REM_MAX)
	print(INV_BYTE == 0)
	res := expect_fault(read_over)
	print(res.is_ok())
}
// expect-exit: 0
// expect-stdout: 42
// expect-stdout: 9223372036854775807
// expect-stdout: 9223372036854775807
// expect-stdout: 5
// expect-stdout: true
// expect-stdout: true
