// conform: tags=diagnostics
// conform: phase=check
type State {
	count Int
}

fn increment(state &State) Int {
	state.count += 1
	return state.count
}

type Options {
	state State
	count Int = increment(state)
}

fn construct(state &State) Options {
	return Options(state: state.clone())
}
// expect-error: MS3000 8:5 cannot mutate field of immutable `state`; declare `state` as `var` or pass `var`
