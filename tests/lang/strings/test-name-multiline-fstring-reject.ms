// conform: tags=diagnostics,parser,strings,tier-core
// conform: phase=check
test f"""
line one
line two
""" {
	void
}
// expect-error: MS1000 3:6-6:4 test names are one-line text; write them with a single pair of quotes
