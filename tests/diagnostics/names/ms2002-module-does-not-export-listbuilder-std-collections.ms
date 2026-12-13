// conform: tags=diagnostics
// conform: phase=check
import (
	Bytes from "@std/bytes.ms",
	ListBuilder,
	MapBuilder,
	SetBuilder,
	filled,
	map_from_entries from "@std/collections/collections.ms",
	ErrorCategory, TextError, category from "@std/errors.ms",
)

fn bytes() Bytes => Bytes([1])

fn build() List[Int] => ListBuilder[Int]().freeze()

fn text_error(message &String) TextError => TextError(message)
// expect-error: MS2002 5:5-5:16 module does not export ListBuilder
// expect-error: MS2002 6:5-6:15 module does not export MapBuilder
// expect-error: MS2002 7:5-7:15 module does not export SetBuilder
// expect-error: MS2002 10:5-10:18 unknown standard module @std/errors.ms; run 'ms search' to list standard modules
// expect-error: MS2002 10:20-10:29 unknown standard module @std/errors.ms; run 'ms search' to list standard modules
// expect-error: MS2002 10:31-10:39 unknown standard module @std/errors.ms; run 'ms search' to list standard modules
// expect-error: MS2001 17:32 unknown type TextError
// expect-error: MS2001 15:25 unknown binding ListBuilder
// expect-error: MS2001 17:45 unknown binding TextError; did you mean 'text_error'?
// expect-fix: 17:45-17:54 "text_error"
