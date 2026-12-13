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
// expect-error: MS2002 4:5-4:15 module does not export SetBuilder; run 'ms search SetBuilder' to find it
// expect-error: MS2001 9:5 unknown binding SetBuilder; run 'ms search SetBuilder' to look up stdlib or project symbols
