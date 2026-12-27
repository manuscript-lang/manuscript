// conform: tags=diagnostics,match,tier-core
// conform: phase=check

enum Color {
	Red
	Green
	Blue
}

enum Val {
	Num(x Int)
	Txt(x String)
	Pair(a Int, b Int)
}

fn dup_int(n Int) Int {
	return match n {
		1 | 1 => 1
		_ => 0
	}
}

fn dup_enum(c Color) Int {
	return match c {
		Red | Red => 1
		_ => 0
	}
}

fn wildcard_in_or(n Int) Int {
	return match n {
		1 | _ => 1
	}
}

fn overlap_ranges(n Int) Int {
	return match n {
		0..10 => 1
		5..15 => 2
		_ => 0
	}
}

fn lit_in_range(n Int) Int {
	return match n {
		0..=9 => 1
		5 => 2
		_ => 0
	}
}

fn range_over_lit(n Int) Int {
	return match n {
		5 => 1
		0..=9 => 2
		_ => 0
	}
}

fn empty_ranges(n Int) Int {
	return match n {
		5..5 => 1
		10..2 => 2
		10..=2 => 3
		_ => 0
	}
}

fn non_int_ranges(s &String, b Bool, c Color) Int {
	x := match s {
		"a"..="z" => 1
		_ => 0
	}
	y := match b {
		false..=true => 1
		_ => 0
	}
	z := match c {
		Red..=Blue => 1
		_ => 0
	}
	return x + y + z
}

fn mismatched_names(v &Val) Int {
	return match v {
		Num(a) | Pair(b, _) => 1
		_ => 0
	}
}

fn mismatched_types(v &Val) Int {
	return match v {
		Num(x) | Txt(x) => 1
		_ => 0
	}
}
