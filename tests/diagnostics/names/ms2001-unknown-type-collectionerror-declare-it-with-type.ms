// conform: tags=diagnostics
// conform: phase=check
enum Other {
	OutOfRange
}

fn other() Other => Other.OutOfRange

fn standard() CollectionError => CollectionError.OutOfRange

fn recognize(value &Other) Int {
	match value {
		OutOfRange => return 1
	}
}
// expect-error: MS2001 9:15 unknown type CollectionError; run 'ms search CollectionError' to look up standard or project types
// expect-error: MS2001 9:34 unknown binding CollectionError; run 'ms search CollectionError' to look up stdlib or project symbols
