// conform: tags=diagnostics,ownership,tier-core
// conform: phase=check
// conform: origin=design/proposals/argument-modes-in-signatures.md
type Command {
	name String
	kids List[Command]
}

fn hold Command.child(name &String) &Command? {
	for kid in self.kids {
		if kid.name == name { return kid }
	}
	return null
}

fn node_at(hold node &Command, path &List[String], from UInt) Command? {
	if from >= path.length() { return node }

	next := node.child(path[from])
	if next != null { return node_at(next, path, from + 1) }

	return null
}
// expect-error: MS3000 16:1 the result is a part of a `hold` argument but its type is an owned value; write `&` before the result type to return the part as a borrow, or build a new value
