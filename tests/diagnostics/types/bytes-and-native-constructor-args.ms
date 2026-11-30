// conform: tags=types,tier-stdlib
// conform: phase=check
// `Bytes(...)` accepts at most one `List[UInt8]` or `List[Int]` argument, and
// other native type constructors (`Map`, etc.) reject unexpected arguments.
import Bytes from "@std/bytes.ms"

fn main() Void {
	b1 := Bytes("secret")
	b2 := Bytes(12345)
	xs := ["hello"]
	b3 := Bytes(xs)
	b4 := Bytes([1], [2])
	m := Map[String, Int](12345)
	print(b1.length() + b2.length() + b3.length() + b4.length() + m.length())
}
// expect-error: MS3001 8:17 expected List[UInt8] or List[Int], found String (in argument of Bytes); to encode a String as UTF-8 bytes, call `.to_bytes()`
// expect-error: MS3001 9:17 expected List[UInt8] or List[Int], found Int (in argument of Bytes)
// expect-error: MS3001 11:17 expected List[UInt8] or List[Int], found List[String] (in argument of Bytes)
// expect-error: MS3000 12:22 too many positional arguments; every parameter is already supplied, so remove this argument
// expect-error: MS3000 13:27 too many positional arguments; every parameter is already supplied, so remove this argument
