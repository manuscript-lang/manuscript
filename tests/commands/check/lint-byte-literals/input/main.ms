import Bytes, BytesBuilder from "@std/bytes.ms"

fn quoted(raw &Bytes) Bool {
	var out = BytesBuilder()
	c := raw.get(0)
	out.append(34)
	if c == 34 { return true }
	if c.to_int() == 10 { return true }
	if c >= 48 and c <= 57 { return true }
	return c < 10
}

fn main() Void {
	print(quoted(Bytes([1])))
}
