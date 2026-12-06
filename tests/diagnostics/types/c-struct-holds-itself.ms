// conform: tags=types,diagnostics,tier-core
// conform: phase=check
// A C struct that holds itself by value, directly or through another, has no finite
// size.
extern type Node {
	next Link
}

extern type Link {
	node Node
}

extern fn visit(node Node) Void

export fn main() Int {
	return 0
}
// expect-error: MS3000 6:5 C struct Node holds itself through field next, so it would be infinitely large; hold the other struct through a Ptr
// expect-error: MS3000 10:5 C struct Link holds itself through field node, so it would be infinitely large; hold the other struct through a Ptr
