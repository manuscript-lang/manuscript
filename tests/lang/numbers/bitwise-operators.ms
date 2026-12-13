// conform: tags=numbers,tier-core
// conform: phase=run
// conform: origin=bitwise operators: & | ^ ~ << >> >>> over every integer type
// Precedence puts shifts below `+` and above `&`, then `^`, then `|`, so a mask test
// needs no parentheses. A shift by 64 or more leaves 0 (or the sign for `>>`); a sized
// type wraps what it shifts out.
fn show(label &String, value Int) Void {
	print(f"{label} {value}\n")
}

fn main() Void {
	a := 0xF0
	b := 0x3C
	show("and", a & b)
	show("or", a | b)
	show("xor", a ^ b)
	show("not", ~a)
	show("precedence", 1 + 2 << 3 & 0xFF ^ 5 | 8)
	show("mask test", if a & 0x80 == 0x80 { 1 } else { 0 })
	show("shl", 1 << 10)
	show("shl 63", 1 << 63)
	show("shl 64", 1 << 64)
	show("shl 200", 1 << 200)
	show("sar", -16 >> 2)
	show("sar 64", -5 >> 64)
	show("sar positive 64", 5 >> 64)
	show("shr", -16 >>> 60)
	show("shr 0", -16 >>> 0)
	show("shr 64", -16 >>> 64)

	count := 3
	show("variable count", 1 << count)

	var m = 0xFF
	m &= 0x0F
	m |= 0x100
	m <<= 2
	m >>= 1
	m ^= 1
	m >>>= 1
	show("compound", m)

	byte UInt8 := 200
	show("UInt8 shl", (byte << 1).to_int())
	show("UInt8 not", (~byte).to_int())
	show("UInt8 shr", (byte >> 3).to_int())
	show("UInt8 shr 9", (byte >> 9).to_int())

	small Int8 := -100
	show("Int8 shl", (small << 1).to_int())
	show("Int8 sar", (small >> 2).to_int())
	show("Int8 not", (~small).to_int())

	minus_one Int8 := -1
	show("Int8 shr", (minus_one >>> 1).to_int())

	wide UInt64 := 18446744073709551615
	show("UInt64 shr", (wide >> 60).to_int() or 0)
	show("UInt64 and", (wide & 255).to_int() or 0)
	show("UInt64 not", (~wide).to_int() or 0)
}
