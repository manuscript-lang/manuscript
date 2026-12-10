// conform: tags=diagnostics,try-result
// conform: phase=check
// The suffix composes with `?`, with itself, with function types and with type arguments.
import Promise from "@std/concurrency/promise.ms"

fn nested(value Int!!) Int! => value?

fn maybe(value (Int!)?) Int! {
	if value != null { return value }
	return ok(0)
}

fn call(make (fn() Int)!) Int! {
	run := make?
	return ok(run())
}

fn waited(pending &Promise[Int!]) Int! => pending.wait()?

fn matched(value &Int!) String {
	match value {
		ok(number) => return number.to_string()
		error(cause) => return cause.message.clone()
	}
}
// expect-exit: 0
