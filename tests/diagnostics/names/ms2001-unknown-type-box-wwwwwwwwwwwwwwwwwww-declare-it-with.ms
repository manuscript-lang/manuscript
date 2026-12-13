// conform: tags=diagnostics
// conform: phase=check
fn map_box[T, U_wwwwwwwwwwww](
	b_wwwwwwwwwwwwwwwwwwwwwwww &Box_wwwwwwwwwwwwwwwwwww[T],
	f_wwwwwwwwwww fn(&T) U_wwwwwwwwwwww
) Box_wwwwwwwwwwwwwwwwwww[U_wwwwwwwwwwww] {
	return b_wwwwwwwwwwwwwwwwwwwwwwww
}
// expect-error: MS2001 4:33 unknown type Box_wwwwwwwwwwwwwwwwwww; run 'ms search Box_wwwwwwwwwwwwwwwwwww' to look up standard or project types
// expect-error: MS2001 6:3 unknown type Box_wwwwwwwwwwwwwwwwwww; run 'ms search Box_wwwwwwwwwwwwwwwwwww' to look up standard or project types
