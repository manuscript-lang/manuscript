// conform: tags=lists,tier-core
// conform: phase=run
import stderr from "@std/io/io.ms"

D := {"one": 1, "two": 2}

fn say(s String) Void {
	void stderr().write(s + "\n")
}

fn main() Int {
	say("a")
	var key = "on"
	key = key + "e"
	say("b")
	say(f"{D.contains(key)}")
	return 0
}
