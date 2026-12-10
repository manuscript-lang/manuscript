// expect-debug: allocs=42 alloc_bytes=2436
// expect-release: allocs=42 alloc_bytes=2436
// Trimming through a function that returns an owned clone; `trim` itself now returns an
// owned value, so view_owned_result.ms matches this count.
type Line {
	text String
}

fn body(l &Line) String {
	return l.text.trim().clone()
}

fn size(l &Line) UInt {
	return body(l).length()
}

export fn main() Int {
	var total UInt = 0

	for i in 0..20 {
		l := Line(f"  a line of text that is long enough to live on the heap {i}  ")
		total += size(l)
	}

	return (total - total).to_int() or 1
}
