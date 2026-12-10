// The state and the expression generators of the fuzz programs: a typed value tracker
// (`Gen`) and Int, Float, String, Bool and list expressions whose values are tracked
// while generating.
import (
	Checked, MAX_INT, MIN_INT, Rng, below, chance, checked_difference, checked_product,
	checked_quotient, checked_remainder, checked_sum, index_below, pick, range, rng_new
) from "./fuzz_rng.ms"

export WORDS List[String] := [
	"alpha", "beta", "gamma", "delta", "ms", "x", "hello world", "  padded  ",
	"Tab\\there", "line\\nbreak", "quote\\\"d", "back\\\\slash", "brace{s}", "héllo",
	"日本語", "naïve", "emoji 😀", "", "a", "MiXeD CaSe", "42"
]

export type IntVar {
	name String
	value Int
}

// `chars` is -1 when the length is not tracked.
export type StrVar {
	name String
	chars Int
}

export type ListVar {
	name String
	items List[Int]
}

export type IntExpr {
	code String
	ok Bool
	value Int
}

export type StrExpr {
	code String
	chars Int
}

export type ListExpr {
	code String
	items List[Int]
}

export type Gen {
	rng Rng
	ints List[IntVar]
	floats List[String]
	bools List[String]
	strs List[StrVar]
	lists List[ListVar]
	next_id Int
	out List[String]
	helpers List[String]
	tags List[String]
	// Line counts of `out` at statement boundaries (safe places to splice).
	bounds List[Int]
}

export fn gen_new(seed Int) Gen {
	return Gen(
		rng: rng_new(seed), ints: [], floats: [], bools: [], strs: [], lists: [],
		next_id: 0, out: [], helpers: [], tags: ["fuzz"], bounds: []
	)
}

export fn id(var g &Gen, prefix &String) String {
	g.next_id += 1
	return f"{prefix}{g.next_id}"
}

export fn braced(code &String) String {
	return "{" + code + "}"
}

export fn int_literal(var rng &Rng) Int {
	bucket := below(rng, 100)
	if bucket < 70 { return range(rng, -50, 50) }
	if bucket < 90 { return range(rng, -1000000, 1000000) }
	if bucket < 98 { return range(rng, -1000000000000, 1000000000000) }

	choices List[Int] := [MAX_INT, MIN_INT, MAX_INT - 1, MIN_INT + 1, 0, 1, -1]
	return choices[index_below(rng, choices.length())]
}

// Source text of an Int literal; negatives are parenthesized so they nest anywhere.
export fn int_code(n Int) String {
	if n == MIN_INT { return "(-9223372036854775808)" }
	if n < 0 { return f"({n})" }

	return f"{n}"
}

export fn float_literal(var rng &Rng) String {
	kind := below(rng, 10)
	if kind == 0 { return "0.0" }
	if kind == 1 { return f"{range(rng, 0, 9)}.5" }
	if kind == 2 { return f"{range(rng, 0, 1000)}.25" }

	if kind == 3 {
		mantissa := range(rng, 1, 9)
		exponent := range(rng, -9, 25)
		return f"{mantissa}.0e{exponent}"
	}

	whole := range(rng, 0, 999)
	frac := range(rng, 0, 999)
	padded := if frac < 10 { f"00{frac}" } else { if frac < 100 { f"0{frac}" } else { f"{frac}" } }
	return f"{whole}.{padded}"
}

// The characters of `word` once escapes are processed.
export fn escaped_len(word &String) UInt {
	var n UInt = 0
	var skip = false

	for c in word.chars() {
		if skip {
			skip = false
			continue
		}

		if c == "\\" { skip = true }
		n += 1
	}

	return n
}

export fn int_leaf(var g &Gen) IntExpr {
	if not g.ints.is_empty() and chance(g.rng, 55) {
		v := g.ints[index_below(g.rng, g.ints.length())].clone()
		return IntExpr(code: v.name.clone(), ok: true, value: v.value)
	}

	n := int_literal(g.rng)
	return IntExpr(code: int_code(n), ok: true, value: n)
}

fn binary(code &String, left, right &IntExpr, result &Checked) IntExpr {
	return IntExpr(
		code: code.clone(), ok: left.ok and right.ok and result.ok, value: result.value
	)
}

ARITHMETIC_OPERATORS := ["+", "-", "*", "/", "%"]

// The operator of the arithmetic form numbered `which` (0..8): `+` for 0..2, `-` for 3
// and 4, `*` for 5 and 6, then `/` and `%`.
fn arithmetic_index(which Int) Int {
	if which <= 2 { return 0 }
	if which <= 6 { return (which - 1) / 2 }

	return which - 4
}

fn arithmetic(index, x, y Int) Checked {
	if index == 0 { return checked_sum(x, y) }
	if index == 1 { return checked_difference(x, y) }
	if index == 2 { return checked_product(x, y) }
	if index == 3 { return checked_quotient(x, y) }

	return checked_remainder(x, y)
}

// A binary Int expression: the operator is picked by `which` (0..8).
fn int_arithmetic(var g &Gen, which, depth Int) IntExpr {
	a := int_expr(g, depth - 1)
	b := int_expr(g, depth - 1)
	index := arithmetic_index(which)
	return binary(
		f"({a.code} {ARITHMETIC_OPERATORS[index]} {b.code})", a, b,
		arithmetic(index, a.value, b.value)
	)
}

fn int_negation(var g &Gen, depth Int) IntExpr {
	a := int_expr(g, depth - 1)
	if a.value == MIN_INT { return IntExpr(code: f"(-{a.code})", ok: false, value: 0) }

	return IntExpr(code: f"(-{a.code})", ok: a.ok, value: -a.value)
}

fn int_string_length(var g &Gen) IntExpr {
	if g.strs.is_empty() { return int_leaf(g) }

	s := g.strs[index_below(g.rng, g.strs.length())].clone()
	g.tags.append("strings")
	return IntExpr(
		code: f"({s.name}.scalar_length().to_int() or 0)", ok: s.chars >= 0,
		value: s.chars
	)
}

fn int_list_read(var g &Gen) IntExpr {
	if g.lists.is_empty() { return int_leaf(g) }

	l := g.lists[index_below(g.rng, g.lists.length())].clone()
	g.tags.append("lists")
	if chance(g.rng, 50) or l.items.is_empty() {
		return IntExpr(
			code: f"({l.name}.length().to_int() or 0)", ok: true,
			value: (l.items.length().to_int() or 0)
		)
	}

	i := index_below(g.rng, l.items.length())
	return IntExpr(code: f"{l.name}[{i}]", ok: true, value: l.items[i])
}

// An Int expression and its value; `ok` is false when evaluating it faults.
export fn int_expr(var g &Gen, depth Int) IntExpr {
	if depth == 0 or chance(g.rng, 25) { return int_leaf(g) }

	which := below(g.rng, 12)
	if which <= 8 { return int_arithmetic(g, which, depth) }
	if which == 9 { return int_negation(g, depth) }
	if which == 10 { return int_string_length(g) }

	return int_list_read(g)
}

// Retries until the expression does not fault.
export fn safe_int(var g &Gen, depth Int) IntExpr {
	for _attempt in 0..24 {
		e := int_expr(g, depth)
		if e.ok { return e }
	}

	n := range(g.rng, -20, 20)
	return IntExpr(code: int_code(n), ok: true, value: n)
}

export fn float_expr(var g &Gen, depth Int) String {
	if depth == 0 or chance(g.rng, 30) {
		if not g.floats.is_empty() and chance(g.rng, 50) {
			return pick(g.rng, g.floats)
		}
		return float_literal(g.rng)
	}

	a := float_expr(g, depth - 1)
	b := float_expr(g, depth - 1)
	which := below(g.rng, 6)
	if which <= 1 { return f"({a} + {b})" }
	if which == 2 { return f"({a} - {b})" }
	if which <= 4 { return f"({a} * {b})" }

	return f"({a} / {b})"
}

fn str_leaf(var g &Gen) StrExpr {
	if not g.strs.is_empty() and chance(g.rng, 45) {
		v := g.strs[index_below(g.rng, g.strs.length())].clone()
		return StrExpr(code: v.name.clone(), chars: v.chars)
	}

	word := pick(g.rng, WORDS)
	return StrExpr(code: "\"" + word + "\"", chars: (escaped_len(word).to_int() or 0))
}

// The methods of a String that return a String, picked by `which` 3..6; `trim` is the
// one that loses the tracked length.
STR_METHODS := ["upper", "lower", "trim", "reverse"]

// A String expression built over `a`, in the form numbered `which` (0..8).
fn str_compound(var g &Gen, a &StrExpr, which, depth Int) StrExpr {
	if which <= 2 {
		b := str_expr(g, depth - 1)
		chars := if a.chars >= 0 and b.chars >= 0 { a.chars + b.chars } else { -1 }
		return StrExpr(code: f"({a.code} + {b.code})", chars: chars)
	}

	if which <= 6 {
		method := STR_METHODS[which - 3]
		return StrExpr(
			code: f"{a.code}.{method}()", chars: if which == 5 { -1 } else { a.chars }
		)
	}

	if which == 7 {
		n := safe_int(g, 1)
		return StrExpr(
			code: "(f\"" + braced(n.code) + ":\" + " + a.code + ")", chars: -1
		)
	}

	b := str_expr(g, 0)
	c := str_expr(g, 0)
	return StrExpr(code: f"{a.code}.replace({b.code}, {c.code})", chars: -1)
}

export fn str_expr(var g &Gen, depth Int) StrExpr {
	if depth == 0 or chance(g.rng, 35) { return str_leaf(g) }

	a := str_expr(g, depth - 1)
	return str_compound(g, a, below(g.rng, 9), depth)
}

// A comparison of two operands of one type, the form numbered `which` (0..3).
fn bool_comparison(var g &Gen, which, depth Int) String {
	if which == 0 {
		a := safe_int(g, depth - 1)
		b := safe_int(g, depth - 1)
		op := pick(g.rng, ["<", "<=", ">", ">=", "==", "!="])
		return f"({a.code} {op} {b.code})"
	}

	if which == 1 {
		a := float_expr(g, depth - 1)
		b := float_expr(g, depth - 1)
		op := pick(g.rng, ["<", ">", "==", "!="])
		return f"({a} {op} {b})"
	}

	if which == 2 {
		a := str_expr(g, depth - 1)
		b := str_expr(g, 0)
		method := pick(g.rng, ["contains", "starts_with", "ends_with"])
		return f"{a.code}.{method}({b.code})"
	}

	a := str_expr(g, depth - 1)
	b := str_expr(g, depth - 1)
	op := pick(g.rng, ["==", "!="])
	return f"({a.code} {op} {b.code})"
}

// A Bool built from other Bools or a String, the form numbered `which` (4..8).
fn bool_logic(var g &Gen, which, depth Int) String {
	if which == 4 { return f"(not {bool_expr(g, depth - 1)})" }

	if which <= 7 {
		left := bool_expr(g, depth - 1)
		right := bool_expr(g, depth - 1)
		return if which <= 6 { f"({left} and {right})" } else { f"({left} or {right})" }
	}

	a := str_expr(g, depth - 1)
	return f"{a.code}.is_empty()"
}

export fn bool_expr(var g &Gen, depth Int) String {
	if depth == 0 or chance(g.rng, 20) {
		if not g.bools.is_empty() and chance(g.rng, 50) { return pick(g.rng, g.bools) }
		return if chance(g.rng, 50) { "true" } else { "false" }
	}

	which := below(g.rng, 9)
	if which <= 3 { return bool_comparison(g, which, depth) }

	return bool_logic(g, which, depth)
}

fn list_code(items &List[Int]) String {
	parts := items.map(item => int_code(item))
	return "[" + parts.join(", ") + "]"
}

// A list transformed element by element, the form numbered `which` (0..3).
fn list_rewrite(var g &Gen, base &ListVar, which Int) ListExpr {
	if which == 0 {
		k := range(g.rng, 2, 9)
		return ListExpr(
			code: f"{base.name}.map(x => x * {k})", items: base.items.map(x => (x * k))
		)
	}

	if which == 1 {
		k := range(g.rng, -5, 5)
		return ListExpr(
			code: f"{base.name}.filter(x => x > {int_code(k)})",
			items: base.items.filter(x => x > k)
		)
	}

	if which == 2 {
		var items = base.items.clone()
		items.sort()
		return ListExpr(
			code: f"{base.name}.sorted((a, b) => a.compare(b))", items: items
		)
	}

	return ListExpr(code: f"{base.name}.reversed()", items: base.items.reversed())
}

// A list built from a slice of `base` or from `base` and more elements, the form
// numbered `which` (4..8).
fn list_combine(var g &Gen, base &ListVar, which Int) ListExpr {
	if which == 4 {
		other := g.lists[index_below(g.rng, g.lists.length())].clone()
		return ListExpr(
			code: f"{base.name}.concat({other.name})",
			items: base.items.concat(other.items)
		)
	}

	if which <= 6 {
		n := range(g.rng, 0, 4)
		limit := n.to_uint64() or 0
		keep := (0..base.items.length()).filter(
			index => (index < limit) == (which == 5)
		)
		method := if which == 5 { "take" } else { "drop" }
		return ListExpr(
			code: f"{base.name}.{method}({n})",
			items: keep.map(index => base.items[index])
		)
	}

	if which == 7 {
		// append mutates its receiver and returns Void; concat returns a new list.
		k := range(g.rng, -9, 99)
		return ListExpr(
			code: f"{base.name}.concat([{int_code(k)}])", items: base.items.concat([k])
		)
	}

	k := range(g.rng, 1, 4)
	return ListExpr(
		code: f"{base.name}.map(x => x + {k}).filter(x => x % 2 == 0)",
		items: base.items.map(x => x + k).filter(x => x % 2 == 0)
	)
}

// A small bounded list expression with a tracked value.
export fn list_expr(var g &Gen, depth Int) ListExpr {
	if depth == 0 or g.lists.is_empty() or chance(g.rng, 30) {
		n := below(g.rng, 6)
		items := (0..n).map(_index => range(g.rng, -30, 30))

		// An empty literal has no element type; spell one out.
		if items.is_empty() { return ListExpr(code: "[1, 2, 3].take(0)", items: items) }

		return ListExpr(code: list_code(items), items: items)
	}

	base := g.lists[index_below(g.rng, g.lists.length())].clone()
	g.tags.append("closures")

	which := below(g.rng, 9)
	if which <= 3 { return list_rewrite(g, base, which) }

	return list_combine(g, base, which)
}
