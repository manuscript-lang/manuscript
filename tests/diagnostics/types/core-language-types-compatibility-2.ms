// conform: tags=diagnostics,formatter,lists,modules,optional,records,stdlib-errors,strings,tier-stdlib,try-result
// conform: phase=check,parse
// conform: origin=documentation/core-language/types/compatibility.md:43

type Input {
	names List[String?]
}

input := Input([null, "Ada"])
nested List[List[Int]] := [[], [1]]
success Int! := ok(1)
failure Int! := error(Error("unavailable"))
// A constant cannot hold a result built by a call.
incomplete := ok(1)
// expect-error: MS3070 9:10 a constant takes literals, operators, collections, and other constants; compute this value in a function
// expect-error: MS3070 11:17 a constant takes literals, operators, collections, and other constants; compute this value in a function
// expect-error: MS3070 12:17 a constant takes literals, operators, collections, and other constants; compute this value in a function
// expect-error: MS3070 14:15 a constant takes literals, operators, collections, and other constants; compute this value in a function
