// conform: tags=diagnostics
// conform: phase=check
import (
	SetBuilder from "@std/collections/collections.ms",
	CsvOptions from "@std/data/csv.ms",
)

fn example() Void {
	SetBuilder[String]()
	CsvOptions(delimiter: ",", line_ending: "\n")
}
// expect-error: MS2002 4:5-4:15 module does not export SetBuilder
// expect-error: MS2001 9:5 unknown binding SetBuilder
