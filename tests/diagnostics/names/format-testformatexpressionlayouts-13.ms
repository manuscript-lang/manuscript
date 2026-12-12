// conform: tags=closures,diagnostics,formatter,generics,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_layout_test.go:130 TestFormatExpressionLayouts
fn map_box[T, U_wwwwwwwwwwww](
	b_wwwwwwwwwwwwwwwwwwwwwwww &Box_wwwwwwwwwwwwwwwwwww[T],
	f_wwwwwwwwwww fn(&T) U_wwwwwwwwwwww
) Box_wwwwwwwwwwwwwwwwwww[U_wwwwwwwwwwww] {
	return b_wwwwwwwwwwwwwwwwwwwwwwww
}
// expect-error: MS2001 5:33 unknown type Box_wwwwwwwwwwwwwwwwwww; declare it with 'type Box_wwwwwwwwwwwwwwwwwww { ... }' / 'enum Box_wwwwwwwwwwwwwwwwwww { ... }' / 'interface Box_wwwwwwwwwwwwwwwwwww { ... }', declare it as a type parameter, or import it
// expect-error: MS2001 7:3 unknown type Box_wwwwwwwwwwwwwwwwwww; declare it with 'type Box_wwwwwwwwwwwwwwwwwww { ... }' / 'enum Box_wwwwwwwwwwwwwwwwwww { ... }' / 'interface Box_wwwwwwwwwwwwwwwwwww { ... }', declare it as a type parameter, or import it
