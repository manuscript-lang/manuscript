// conform: tags=closures,diagnostics,formatter,maps,strings,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/map_transforms_test.go:12 TestMapTransformContracts
fn wrong(values &Map[String, Int]) Void {
	mapped := values.map_keys((k, v) => v.to_float())
}
// expect-error: MS3021 5:22 Float does not satisfy Hashable; Float has no Hashable implementation, so wrap it in a type with an Int or String key, or use Decimal
