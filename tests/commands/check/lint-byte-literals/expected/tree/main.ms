import Bytes, BytesBuilder from "@std/bytes.ms"

fn quoted(raw &Bytes) Bool {
	var out = BytesBuilder()
	c := raw.get(0)
	out.append(b'"')
	if c == b'"' { return true }
	if c == b'\n' { return true }
	if c >= b'0' and c <= b'9' { return true }
	return c < 10
}

fn main() Void {
	print(quoted(Bytes([1])))
}
