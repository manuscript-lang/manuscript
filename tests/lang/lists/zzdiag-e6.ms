// conform: tags=lists,tier-core
// conform: phase=run
import stderr from "@std/io/io.ms"

T := {"odds": [1, 3, 5]}

fn say(s String) Void {
	void stderr().write(s + "\n")
}

fn main() Int {
	say("start")
	say(f"{T.length()}")
	k := T.keys()
	say("keys")
	say(f"{k}")
	return 0
}
