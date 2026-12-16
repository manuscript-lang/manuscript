// conform: tags=diagnostics
// conform: phase=check
// A resource field leaves a local `var` holder only as `part := holder.field`, refilled
// by the next statement.
type Marker {
	id Int
}

fn move Marker.close() Void! { return ok() }

type Holder {
	marker Marker
}

fn run() Void {
	var holder = Holder(Marker(1))
	var taken = holder.marker
	void taken.id
}
// expect-error: MS3000 17:9 cannot bind `var` to resource field of `holder`; take it with `part := owner.field` and refill `owner.field = ...`
