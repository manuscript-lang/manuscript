// conform: tags=diagnostics
// conform: phase=check
import panic from "@std/core.ms"

fn take(values &List[Int]) Void => void

fn show(label &String) Void => void

fn in_list() Int {
	take([panic("no")])
}

fn in_text() Int {
	show(f"got {panic("no")}")
}

fn in_dropped_value() Int {
	void [panic("no")]
}
// expect-exit: 0
