// conform: tags=diagnostics,tier-core
// conform: phase=check
// conform: origin=pkg/checker/layout_diagnostics_test.go:106 TestStructuralPropertiesShareRepeatedDependencies
fn equal(left &Layer32, right &Layer32) Bool => return left == right
// expect-error: MS2001 4:16 unknown type Layer32; run 'ms search Layer32' to look up standard or project types
// expect-error: MS2001 4:32 unknown type Layer32; run 'ms search Layer32' to look up standard or project types
