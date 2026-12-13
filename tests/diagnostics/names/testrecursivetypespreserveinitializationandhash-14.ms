// conform: tags=diagnostics,tier-core
// conform: phase=check
// conform: origin=pkg/compiler/recursive_types_test.go:47 TestRecursiveTypesPreserveInitializationAndHashing
fn compare(left &Node, right &Node) Bool => return left == right
// expect-error: MS2001 4:18 unknown type Node; run 'ms search Node' to look up standard or project types
// expect-error: MS2001 4:31 unknown type Node; run 'ms search Node' to look up standard or project types
