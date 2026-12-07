bench "sum" per 10 {
	var total = 0
	for i in 0..10 {
		total += i
	}
	total
}

bench "empty loop" {
	var count = 0
	for i in 0..100 {
		count += 1
	}
	count
}
