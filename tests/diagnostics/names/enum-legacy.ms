// conform: phase=check
// conform: tags=alternatives,diagnostics,parser,tier-core
export opaque type Legacy {
	case Ready
}
// expect-error: MS2001 4:10 unknown type Ready; run 'ms search Ready' to look up standard or project types
