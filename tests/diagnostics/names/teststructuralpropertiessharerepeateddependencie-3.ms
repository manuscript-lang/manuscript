// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/layout_diagnostics_test.go:105 TestStructuralPropertiesShareRepeatedDependencies
fn hash(value &Layer32) Int => return value.hash()
// expect-error: MS2001 4:16 unknown type Layer32; run 'ms search Layer32' to look up standard or project types
