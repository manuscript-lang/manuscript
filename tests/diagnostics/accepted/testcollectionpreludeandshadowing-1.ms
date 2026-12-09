// conform: tags=diagnostics,faults,formatter,lists,maps,strings,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/prelude_test.go:32 TestCollectionPreludeAndShadowing
import panic from "@std/core.ms"

fn use() Int {
	nested List[List[Int]] := [[], [1]]
	empty Map[String, Int] := {}
	void empty

	var chain_1 = Map[String, Int]()
	chain_1.add("a", nested[1][0])
	return chain_1.get("a") or panic("called get() on null")
}
// expect-exit: 0
