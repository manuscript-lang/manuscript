import Bytes, BytesBuilder from "@std/bytes.ms"

fn fill(n Int) Bytes {
	var out = BytesBuilder()
	out.reserve(n)
	for at in 0..n {
		out.append((at % 251).to_uint8() or 0)
	}
	return out.build()
}

fn main() Void {
	print(fill(10).length())
}
