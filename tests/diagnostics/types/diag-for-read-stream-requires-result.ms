// conform: tags=diagnostics,types,tier-core
// conform: phase=check
// conform: origin=bug bash: iterating a ReadStream in a non-Result function or wrong-error Result passed check and ICEd during lowering
import from_list from "@std/io/streams.ms"

fn plain() Void {
	var stream = from_list([1, 2, 3])
	for x in stream {
		print(x)
	}
}

fn wrong_err() Void!String {
	var stream = from_list([1, 2, 3])
	for x in stream {
		print(x)
	}
	return ok(void)
}

fn in_lambda() Void {
	f := () => {
		var stream = from_list([1, 2, 3])
		for x in stream {
			print(x)
		}
	}

	f()
}
// expect-error: MS3000 8:5 iterating a ReadStream propagates read errors, so the enclosing function must return Result[T, E]; declare this function to return Result[T, E], or call '.next()' in a loop to handle errors
// expect-error: MS3000 15:5 iterating a ReadStream requires the same error type; this function returns Result[Void, String] but the stream fails with Error, so change the return error type or call '.next()' in a loop and translate the error with map_error
// expect-error: MS3000 24:9 iterating a ReadStream inside a lambda propagates errors from the lambda, whose result is Void; write the lambda's result as a Result, or call '.next()' in a loop to handle errors
