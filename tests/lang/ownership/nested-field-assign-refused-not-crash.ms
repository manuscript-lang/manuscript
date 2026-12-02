// conform: tags=ownership,lists
// conform: phase=run
type Slot {
	name, ty String
	mutating Bool = false
	refs List[String] = []
	mode String = ""
}

type Fact {
	key String
	slots List[Slot] = []
	has_result Bool = false
	result Slot = Slot("", "")
}

fn refs_of(files List[String], at Int, nodes List[Int], known Set[String]) List[String] => ["a"]

fn attach(files List[String], var facts List[Fact]) Void {
	known := Set[String]()
	for at in 0..files.length() {
		for decl in [1, 2] {
			count := 2
			for i in 0..count {
				facts[at].slots[i].refs = refs_of(files, at, [i], known)
			}
			facts[at].result.refs = refs_of(files, at, [decl], known)
		}
	}
}

fn main() Int {
	var facts = [Fact("a", [Slot("x", "Int"), Slot("y", "Int")])]
	attach(["f"], facts)
	print(f"{facts[0].result.refs.length()}")
	return 0
}
// expect-exit: 1
// expect-stderr: nested-field-assign-refused-not-crash.ms:27:13: this value would be copied implicitly, but `.clone()` is the only copy; write `.clone()`, move it, or borrow it
// expect-stderr:   while lowering `attach`
// expect-stderr:
