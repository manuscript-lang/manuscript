// Adds two integers.
export fn add(a, b Int) Int {
	return a + b
}

export fn choose[T](
	// don't break, (or close)
	first T,  // first choice
	/* fallback { value } */
	second T,
) T {
	return first
}
