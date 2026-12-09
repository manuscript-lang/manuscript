// conform: tags=lists,tier-core
// conform: phase=run
import stderr from "@std/io/io.ms"

D := {"one": 1, "a-key-longer-than-fifteen-bytes": 2}

fn say(s String) Void {
	void stderr().write(s + "\n")
}

fn main() Int {
	say("start")
	v := D.get("a-key-longer-than-fifteen-bytes") or -1
	say("got")
	say(f"{v}")
	return 0
}
