// conform: tags=numbers,tier-core
// conform: phase=run
// conform: origin=bitwise operators on Int16, Int32, UInt16 and UInt32: wrapping, ~, and >>> counts of 0 and 64 or more
fn main() Void {
	a Int16 := 0x4000
	print(f"{(a << 1).to_int()} {(a << 64).to_int()} {(~a).to_int()} {(-a >> 3).to_int()} {(-a >>> 0).to_int()} {(-a >>> 70).to_int()}\n")
	b Int32 := 0x4000_0000
	print(f"{(b << 1).to_int()} {(b << 99).to_int()} {(~b).to_int()} {(-b >> 3).to_int()} {(-b >>> 0).to_int()} {(-b >>> 64).to_int()}\n")
	c UInt16 := 0xF00F
	print(f"{(c << 4).to_int()} {(c >> 4).to_int()} {(c >>> 4).to_int()} {(~c).to_int()} {(c >>> 0).to_int()} {(c >>> 64).to_int()} {(c << 64).to_int()}\n")
	d UInt32 := 0xF000_000F
	print(f"{(d << 4).to_int()} {(d >> 4).to_int()} {(d >>> 4).to_int()} {(~d).to_int()} {(d >>> 0).to_int()} {(d >> 100).to_int()} {(d & 0xFF).to_int()}\n")
}
