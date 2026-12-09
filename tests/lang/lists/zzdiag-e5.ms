// conform: tags=lists,tier-core
// conform: phase=run
import stderr from "@std/io/io.ms"

C := {"a": 1, "b": 2}

fn say(s String) Void {
	void stderr().write(s + "\n")
}

fn main() Int {
	say("start")
	var owned = C
	say("cloned")
	owned.add("c", 3)
	say("added")
	say(f"{owned.length()} {C.length()}")
	return 0
}
