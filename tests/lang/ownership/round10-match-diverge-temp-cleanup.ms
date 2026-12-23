// conform: tags=ownership
// conform: phase=run
// Regression test for Round 10 HIR temp-lifetime fixes: Outer-expression temporaries
// (heap Strings and Closeable resources) are properly dropped/closed when a nested
// match expression arm exits via return, break, continue, or ?.
type Token {
	id Int
	label String
}

fn move Token.close() Void! {
	print(f"closed {self.id}")
	return ok()
}

fn take_pair(a Token, b Int) Int => b

fn take_str_pair(a String, b UInt) UInt => a.length() + b

fn make_heap(tag &String) String => "heap_temp_payload_longer_than_inline_" + tag

fn fail_int() Int! => error(Error("boom"))

fn leak_on_return(flag Bool) Int {
	return take_pair(
		Token(id: 1, label: make_heap("ret")),
		match flag {
			true => { return 99 } false => 2
		}
	)
}

fn leak_str_on_return(flag Bool) UInt {
	return take_str_pair(
		make_heap("ret_str"),
		match flag {
			true => { return 88 } false => 2
		}
	)
}

fn leak_on_break() Int {
	var hits = 0
	for i in 0..3 {
		hits += take_pair(
			Token(id: 20 + i, label: make_heap("brk")),
			match i {
				1 => { break } _ => 1
			}
		)
	}
	return hits
}

fn leak_on_continue() Int {
	var hits = 0
	for i in 0..3 {
		hits += take_pair(
			Token(id: 30 + i, label: make_heap("cont")),
			match i {
				1 => { continue } _ => 1
			}
		)
	}
	return hits
}

fn leak_on_try(flag Bool) Int! {
	return ok(take_pair(
		Token(id: 4, label: make_heap("try")),
		match flag {
			true => fail_int()?
			false => 2
		}
	))
}

fn outer_scoped_closure_in_if(flag Bool) UInt {
	var xs = [1]
	f := if flag {
		() => xs.append(2)
	} else {
		() => xs.append(3)
	}
	f()
	return xs.length()
}

fn main() Void {
	print(leak_on_return(true))
	print(leak_str_on_return(true))
	print(leak_on_break())
	print(leak_on_continue())

	r := leak_on_try(true)
	print(r.is_error())
	print(outer_scoped_closure_in_if(true))
}
