// conform: tags=diagnostics,formatter,interfaces,testing,tier-core
// conform: phase=check,parse
// conform: origin=pkg/build/filesystem_defaults_test.go:116 TestFilesystemImplementationDefaultsOverrideOnlyConcreteCalls
test "filesystem concrete overrides and interface defaults" {
	item := Override(false)
	view := FileSystem(item)
}
// expect-error: MS2001 5:13 unknown binding Override
// expect-error: MS2001 6:13 unknown binding FileSystem
