// conform: tags=testing,tier-core
// conform: phase=check
export fn main() Int {
	host := filesystem()
	return host.read_file("a.txt").length()
}
// expect-error: MS2001 4:13 unknown binding filesystem; run 'ms search filesystem' to look up stdlib or project symbols
