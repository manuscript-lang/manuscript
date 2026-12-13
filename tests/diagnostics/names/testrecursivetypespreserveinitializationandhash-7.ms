// conform: tags=diagnostics,formatter,sets,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/recursive_types_test.go:16 TestRecursiveTypesPreserveInitializationAndHashing
fn f(values &Set[Node]) Void => return
// expect-error: MS2001 4:18 unknown type Node; run 'ms search Node' to look up standard or project types
