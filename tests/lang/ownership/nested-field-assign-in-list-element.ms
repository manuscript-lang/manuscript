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

fn attach(var facts List[Fact], at Int, move refs List[String]) Void {
	facts[at].result.refs = refs
	facts[at].result.mode = "own"
	facts[at].result.mutating = true
	facts[at].slots[0].refs = ["s"]
}

fn main() Int {
	var facts = [
		Fact("a", [Slot("x", "Int")], true, Slot("r", "T")),
		Fact("b", [Slot("y", "Int")], false, Slot("q", "U"))
	]
	attach(facts, 1, ["p", "q"])
	print(f"{facts[0].result.name} {facts[0].result.refs.length()} {facts[0].has_result}")
	r := facts[1].result
	print(f"{r.name} {r.ty} {r.mutating} {r.refs.join(",")} {r.mode} {facts[1].has_result} {facts[1].key}")
	print(f"{facts[1].slots[0].refs.join(",")} {facts[1].slots[0].name}")
	return 0
}
// expect-exit: 0
// expect-stdout: r 0 true
// expect-stdout: q U true p,q own false b
// expect-stdout: s y
