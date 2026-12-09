// conform: tags=strings,tier-core
// conform: phase=run
// conform: origin=chains of text and integers joined in one allocation: lengths around the inline limit, every integer width, empty parts
import print from "@std/core.ms"

fn pad(n UInt) String => "x".repeat(n)

fn main() Int {
	small Int8 := -128
	byte UInt8 := 255
	word Int32 := -2147483648
	wide UInt64 := 18446744073709551615
	big := -9223372036854775807 - 1
	print(f"a{1}b{-22}c{0}")
	print(f"{small}|{byte}|{word}|{wide}|{big}")
	print(f"{pad(0)}[{pad(1)}][{pad(14)}][{pad(15)}][{pad(16)}][{pad(40)}]")
	print(f"{pad(7)}{pad(8)}")
	print(f"{pad(7)}{pad(9)}{pad(3)}")
	print("left " + pad(20) + " right " + pad(2))
	print(f"{pad(30)}{12345}{pad(30)}{-1}")

	var total UInt = 0

	for i in 0..2000 {
		s := f"item-{i}:{i * 3}/{pad((i % 20).to_uint64() or 0)}"
		total += s.length()
	}

	print(total)
	return 0
}
