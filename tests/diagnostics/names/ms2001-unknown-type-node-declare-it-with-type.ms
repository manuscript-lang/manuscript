// conform: tags=diagnostics
// conform: phase=check
fn hash[T Hashable](value &T) Int => return value.hash()

fn f(node &Node) Int => return hash(node)
// expect-error: MS2001 5:12 unknown type Node; run 'ms search Node' to look up standard or project types
