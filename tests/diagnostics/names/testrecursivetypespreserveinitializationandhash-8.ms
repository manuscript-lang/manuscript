// conform: tags=diagnostics,formatter,generics,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/recursive_types_test.go:17 TestRecursiveTypesPreserveInitializationAndHashing
fn hash[T Hashable](value &T) Int => return value.hash()

fn f(node &Node) Int => return hash(node)
// expect-error: MS2001 6:12 unknown type Node; run 'ms search Node' to look up standard or project types
