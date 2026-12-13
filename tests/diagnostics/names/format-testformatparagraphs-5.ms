// conform: tags=control-flow,diagnostics,formatter,match,strings,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_paragraphs_test.go:54 TestFormatParagraphs
fn process(input &String) Int {
	records := parse(input)
	if records.length() == 0 { return 0 }
	if records.length() > 100 { return 1 }

	report := summarize(records)
	payload := encode(report)

	match save(payload) {
		ok(_) => {
			return 0
		}
		error(_) => {
			return 1
		}
	}
}
// expect-error: MS2001 5:16 unknown binding parse; import parse from "@std/data/csv.ms"
// expect-fix: 1:1-1:1 "import parse from \"@std/data/csv.ms\"\n"
// expect-error: MS2001 9:15 unknown binding summarize; run 'ms search summarize' to look up stdlib or project symbols
// expect-error: MS2001 10:16 unknown binding encode; run 'ms search encode' to look up stdlib or project symbols
// expect-error: MS2001 12:11 unknown binding save; run 'ms search save' to look up stdlib or project symbols
