import Wrapper, make_wrapper from "./bridge.ms"

export type Node {
	wrapped Wrapper
}

export fn exercise(path &String) Void {
	held := Node(make_wrapper(path))
	void held.wrapped.node.door.path
}
