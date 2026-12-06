// conform: tags=diagnostics
// conform: phase=check
fn main() Void {
	var counts = [1, 2]
	for var c in counts {
		c += 1
	}
}
// expect-error: MS1000 5:9-5:12 a loop element is read-only, so 'for' takes no 'var'; to change the elements, loop over their positions: 'for i in 0..items.length() { items[i].update() }'
