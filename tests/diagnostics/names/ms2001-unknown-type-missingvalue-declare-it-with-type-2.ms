// conform: tags=diagnostics
// conform: phase=check
enum Other {
	Missing(value Int)
}

fn other() Other => Other.Missing(1)

fn standard() MissingValue => MissingValue.Missing("location")

fn read(value &Other) Int {
	match value {
		Missing(found) => return found
	}
}
// expect-error: MS2001 9:15 unknown type MissingValue; run 'ms search MissingValue' to look up standard or project types
// expect-error: MS2001 9:31 unknown binding MissingValue; run 'ms search MissingValue' to look up stdlib or project symbols
