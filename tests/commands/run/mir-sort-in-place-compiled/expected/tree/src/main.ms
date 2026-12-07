// `sort` in place of plain elements is compiled with its comparator: an Int order becomes the
// integer sort, any other comparator a generated sort; neither calls the runtime's sort.
fn main() Void {
	var xs = [3, 1, 2]
	xs.sort()
	var fs = [2.5, 1.5]
	fs.sort((a, b) => b.compare(a))
	print(xs[0])
	print(fs[0])
}
