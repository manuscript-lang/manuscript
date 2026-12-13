// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/build/expression_conveniences_test.go:15 TestExpressionConvenienceRejections
fn f() Int => return 1 [0]
// expect-error: MS3000 4:22 indexing requires List[T], Map[K, V], Bytes, CMemory[T], or an Indexed[K, V] type; implement 'fn hold Type.at(key K) &V' or use the receiver's lookup method
