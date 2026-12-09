// conform: tags=closures,diagnostics,formatter,modules,stdlib-queues,tier-stdlib
// conform: phase=check,parse
// conform: origin=pkg/tooling/defaults_test.go:14 TestDefaultExpressionsParticipateInTooling
import Queue from "@std/collections/queue.ms"

fn read(state Queue[Int]) UInt {
	return state.length()
}

fn named(state Queue[Int], value UInt = read(state)) UInt {
	return value
}

fn nested(state Queue[Int]) Void {
	_callback := fn(value UInt = read(state)) UInt {
		return value
	}
}
// expect-exit: 0
