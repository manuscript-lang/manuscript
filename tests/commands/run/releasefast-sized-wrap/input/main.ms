fn bump(a Int8, b Int8) Int8 { return a + b }
fn under(a UInt8, b UInt8) UInt8 { return a - b }
fn mul(a Int32, b Int32) Int32 { return a * b }
fn mul16(a UInt16, b UInt16) UInt16 { return a * b }
fn main() Void {
    print(bump(100, 100))
    print(under(3, 5))
    print(mul(65536, 65537))
    print(mul16(300, 300))
}
