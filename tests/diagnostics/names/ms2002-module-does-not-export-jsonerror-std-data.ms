// conform: tags=diagnostics
// conform: phase=check
import (
	hex_decode from "@std/data/encoding.ms",
	JsonError from "@std/data/json.ms",
)

fn general(cause &JsonError) Error {
	return cause
}

fn failed() Void! {
	return error(cause: JsonError.InvalidData)
}

fn forwarded() Void! {
	return failed()
}

fn propagated() Void! {
	bytes := hex_decode(text: "zz")?
	return ok(value: void)
}

fn constructed() Void! {
	return error(cause: JsonError.InvalidData)
}
// expect-error: MS2002 5:5-5:14 module does not export JsonError; run 'ms search JsonError' to find it
// expect-error: MS2001 8:19 unknown type JsonError; run 'ms search JsonError' to look up standard or project types
// expect-error: MS2001 13:25 unknown binding JsonError; run 'ms search JsonError' to look up stdlib or project symbols
// expect-error: MS2001 26:25 unknown binding JsonError; run 'ms search JsonError' to look up stdlib or project symbols
