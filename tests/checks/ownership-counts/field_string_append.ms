// expect-debug: allocs=18 alloc_bytes=33220
// expect-release: allocs=18 alloc_bytes=33220
// Appending to a `var` struct field with `self.out += piece` grows the string in place
// rather than allocating a copy on every iteration.
type Buffer {
	out String
}

fn var Buffer.write(piece &String) Void {
	self.out += piece
}

export fn main() Int {
	var buf = Buffer(out: "")
	for i in 0..2000 {
		buf.write("abcd")
	}
	return if buf.out.length() == 8000 { 0 } else { 1 }
}
