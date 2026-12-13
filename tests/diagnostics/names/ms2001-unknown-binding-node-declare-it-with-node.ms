// conform: tags=diagnostics
// conform: phase=check
type Node {
	next Node?
}

fn main() Void {
	node := Node(node)
}
// expect-error: MS2001 8:18 unknown binding node; run 'ms search node' to look up stdlib or project symbols
