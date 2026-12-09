// conform: tags=lists,tier-core
// conform: phase=run
import stderr from "@std/io/io.ms"

T := {1: [1, 3, 5]}

fn say(s String) Void {
	void stderr().write(s + "\n")
}

fn main() Int {
	say("start")
	v := T.get(1) or []
	say("got")
	say(f"{v}")
	return 0
}
