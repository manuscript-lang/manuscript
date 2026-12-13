// conform: tags=testing,tier-core
// conform: phase=check
fn absent() Int? {
	return Nullable[Int].null
}
// expect-error: MS2001 4:26 Int? has no member null
