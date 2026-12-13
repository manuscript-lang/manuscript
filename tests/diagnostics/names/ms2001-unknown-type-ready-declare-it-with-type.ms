// conform: tags=diagnostics
// conform: phase=check
type Mixed {
	value Int
	case Ready
}
// expect-error: MS2001 5:10 unknown type Ready
