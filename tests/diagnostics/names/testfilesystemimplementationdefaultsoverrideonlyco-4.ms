// conform: tags=diagnostics,formatter,interfaces,testing,tier-core
// conform: phase=check,parse
// conform: origin=pkg/build/filesystem_defaults_test.go:116 TestFilesystemImplementationDefaultsOverrideOnlyConcreteCalls
test "filesystem concrete overrides and interface defaults" {
	item := Override(false)
	view := FileSystem(item)
}
// expect-error: MS2001 5:13 unknown binding Override; run 'ms search Override' to look up stdlib or project symbols
// expect-error: MS2001 6:13 unknown binding FileSystem; run 'ms search FileSystem' to look up stdlib or project symbols
