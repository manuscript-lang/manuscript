// conform: tags=ownership,strings,bytes,tier-core
// conform: phase=run
import Bytes from "@std/bytes.ms"

type Holder {
	text &String
	bytes &Bytes
}

fn make_holder(hold text &String) Holder {
	bytes := text.view_bytes()
	return Holder(text: text, bytes: bytes)
}

fn direct_bytes(hold text &String) &Bytes {
	return text.view_bytes()
}

fn hold Holder.field_bytes() &Bytes {
	return self.text.view_bytes()
}

fn clobber_stack(n Int) Int {
	var acc = 0
	var a = n + 1
	var b = n + 2
	var c = n + 3
	var d = n + 4
	acc = a + b + c + d
	return acc
}

fn main() Void {
	short := "abc,def"
	long := "0123456789abcdef_heap_backed_string"
	h_short := make_holder(short)
	h_long := make_holder(long)
	b_short := direct_bytes(short)
	b_field := h_short.field_bytes()
	void clobber_stack(99)
	print(h_short.bytes.length())
	print(
		h_short.bytes[0] == b'a' and h_short.bytes[3] == b',' and h_short.bytes[
			6
		] == b'f'
	)
	print(h_long.bytes.length())
	print(h_long.bytes[0] == b'0' and h_long.bytes[34] == b'g')
	print(b_short.length())
	print(b_short[0] == b'a' and b_short[6] == b'f')
	print(b_field.length())
	print(b_field[3] == b',')
}
// expect-exit: 0
// expect-stdout: 7
// expect-stdout: true
// expect-stdout: 35
// expect-stdout: true
// expect-stdout: 7
// expect-stdout: true
// expect-stdout: 7
// expect-stdout: true
