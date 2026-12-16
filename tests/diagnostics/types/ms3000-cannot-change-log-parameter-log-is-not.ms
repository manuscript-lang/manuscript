// conform: tags=diagnostics
// conform: phase=check
fn poll_literal_up(log &List[Int], start Int) Void {
	var i = -137

	while i < 1000 {
		log.append(i)
		i += 1
	}
}

fn poll_literal_down(log &List[Int], start Int) Void {
	var i = 500

	while i > 0 {
		log.append(i)
		i -= 1
	}
}

fn poll_literal_nested(log &List[Int], start Int) Void {
	var outer = 0

	while outer < 3 {
		var i = 0

		while i < 70 {
			log.append(i)
			i += 1
		}

		outer += 1
	}
}

fn poll_up(log &List[Int], start Int) Void {
	var i = start

	while i < 1000 {
		log.append(i)
		i += 1
	}
}

fn poll_down(log &List[Int], start Int) Void {
	var i = start

	while i > 0 {
		log.append(i)
		i -= 1
	}
}

fn poll_continue(log &List[Int], start Int) Void {
	var i = start
	var skips = 0

	while i < 1000 {
		if skips < 5 {
			skips += 1
			continue
		}

		log.append(i)
		i += 1
	}
}

fn poll_reset(log &List[Int], start Int) Void {
	var i = start

	while i < 1000 {
		log.append(i)
		i += 1
		if i == 5 {
			i = 0
		}
	}
}

fn poll_nested(log &List[Int], start Int) Void {
	var outer = 0

	while outer < 3 {
		var i = outer

		while i < 70 {
			log.append(i)
			i += 1
		}

		outer += 1
	}
}
// expect-error: MS3000 7:13 cannot pass borrow of immutable `log` to a `var` parameter; declare `log` as `var` or pass `var`
// expect-error: MS3000 16:13 cannot pass borrow of immutable `log` to a `var` parameter; declare `log` as `var` or pass `var`
// expect-error: MS3000 28:17 cannot pass borrow of immutable `log` to a `var` parameter; declare `log` as `var` or pass `var`
// expect-error: MS3000 40:13 cannot pass borrow of immutable `log` to a `var` parameter; declare `log` as `var` or pass `var`
// expect-error: MS3000 49:13 cannot pass borrow of immutable `log` to a `var` parameter; declare `log` as `var` or pass `var`
// expect-error: MS3000 64:13 cannot pass borrow of immutable `log` to a `var` parameter; declare `log` as `var` or pass `var`
// expect-error: MS3000 73:13 cannot pass borrow of immutable `log` to a `var` parameter; declare `log` as `var` or pass `var`
// expect-error: MS3000 88:17 cannot pass borrow of immutable `log` to a `var` parameter; declare `log` as `var` or pass `var`
