// conform: tags=control-flow,tier-core
// conform: phase=check
// `if name := value:` binds the payload of a nullable or Result; a List `get` answers the element itself.
fn main() Void {
	items := [1, 2]
	if item := items[0] {
		print(item)
	}
}
// expect-error: MS3000 6:16 an if binding requires a Result, found Int; use 'if' for a Bool condition, '!= null' for a nullable, or 'match' for other alternatives
