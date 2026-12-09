// conform: tags=lists,maps,strings,tier-core
// conform: phase=run
import stderr from "@std/io/io.ms"
// A module constant list or map is laid out once as static data: reading it costs an index or a probe, and
// an owner that takes it gets its own copy.
NAMES := ["alpha", "beta", "a-string-longer-than-fifteen-bytes", "d"]
BY_KEY := {10: 1, 20: 2, 30: 3, 40: 4}
BY_NAME := {"one": 1, "a-key-longer-than-fifteen-bytes": 2}
GRID := [[1, 2], [3], []]
FLOATS := [1.5, -2.5, 1e3]
FLAGS := [true, false, true]
BYTES List[UInt8] := [1, 255]
TABLES := {"evens": [2, 4], "odds": [1, 3, 5]}
ALIAS := NAMES
NESTED := {"a": {1: 2}, "b": {3: 4, 5: 6}}
LISTED := [{1: 10}, {2: 20}]
WIDE List[Int32] := [1, 2]
NARROW := [1, 2]
DUP := {1: 10, 2: 5, 1: 20}
BITS := [LIMIT_BITS / 3, LIMIT_BITS % 4, LIMIT_BITS & 6, LIMIT_BITS | 8, LIMIT_BITS ^ 5, 1 << 4, -16 >> 2, -16 >>> 60, ~LIMIT_BITS, 1 << 70]
LIMIT_BITS := 13
SPLIT := [7.0 / 2.0]
LIMIT := 7
COMPUTED := [LIMIT * 2 + 1, -LIMIT, 3 - 10]
SCALED := [1.5 * 2.0, 0.5 + 0.25]
LABELS := ["v" + "1", f"limit {LIMIT}", f"{NAMES_FIRST}-{true}"]
NAMES_FIRST := "alpha"
TABLE_OF_OPS := {"sum": LIMIT + 1, f"k{LIMIT}": LIMIT * LIMIT}

enum Color {
	Red
	Green
	Blue
}

enum Shape {
	Dot
	Ring(radius Int)
}

OPT_INTS List[Int?] := [1, null, LIMIT_BITS]
OPT_TEXT List[String?] := ["a", null, "a-string-longer-than-fifteen-bytes", ""]
OPT_LISTS List[List[Int]?] := [[1, 2], null]
COLORS := [Color.Red, Color.Blue, Color.Green]
COLOR_OF := {1: Color.Green, 2: Color.Red}
SHAPES List[Shape] := [Shape.Dot, Shape.Dot]
MAYBE_COLOR List[Color?] := [Color.Blue, null]
BY_NAME_OPT Map[String, Int?] := {"x": 1, "none": null}

fn say(s String) Void {
	void stderr().write(s + "\n")
}

fn main() Int {
	say("start")
	var total = 0
	for i in 0..100000 {
		total += (BY_KEY.get(20) or 0) + (BY_NAME.get("one") or 0) + NAMES[2].length() + GRID[0][1]
	}
	print(f"{total}\n")
	say("p1")
	print(f"{NAMES[0]} {NAMES[2]} {BY_NAME.get("a-key-longer-than-fifteen-bytes") or 0} {BY_KEY.get(99) or -1}\n")
	say("p2")
	print(f"{GRID[1][0]} {GRID[2].length()} {FLOATS[1]} {FLOATS[2]} {FLAGS[1]} {BYTES[1]} {ALIAS[1]}\n")
	say("p3")
	print(f"{TABLES.get("odds") or []} {BY_KEY.length()} {DUP.get(1) or 0}\n")
	say("p4")

	print(f"{NESTED.get("b") or {}} {LISTED[1].get(2) or 0} {WIDE[1]} {NARROW[1]}\n")
	say("p5")

	print(f"{COMPUTED} {SCALED} {LABELS} {TABLE_OF_OPS.get("k7") or 0} {TABLE_OF_OPS.get("sum") or 0}\n")
	say("p6")

	var shift = 4
	var rt = [LIMIT_BITS / 3, LIMIT_BITS % 4, LIMIT_BITS & 6, LIMIT_BITS | 8, LIMIT_BITS ^ 5, 1 << shift, -16 >> 2, -16 >>> (shift + 56), ~LIMIT_BITS, 1 << (shift + 66)]
	print(f"{BITS == rt} {BITS} {SPLIT} {DUP.length()} {DUP.keys()}\n")
	say("p7")

	print(f"{OPT_INTS} {OPT_TEXT} {OPT_LISTS} {COLORS} {COLOR_OF.get(1) or Color.Red} {SHAPES.length()} {MAYBE_COLOR} {BY_NAME_OPT.get("none")}\n")
	say("p8")
	var rt_ints List[Int?] = [1, null, LIMIT_BITS]
	var rt_text List[String?] = ["a", null, "a-string-longer-than-fifteen-bytes", ""]
	print(f"{OPT_INTS == rt_ints} {OPT_TEXT == rt_text} {COLORS == [Color.Red, Color.Blue, Color.Green]}\n")
	say("p9")

	var names = NAMES.clone()
	names.append("e")
	var keys = BY_KEY.clone()
	keys.add(50, 5)
	var table = TABLES.clone()
	table.add("none", [])
	print(f"{names.length()} {NAMES.length()} {keys.length()} {BY_KEY.length()} {table.length()} {TABLES.length()}\n")
	say("p10")

	var owned = NAMES
	owned.append("f")
	var owned_map = BY_NAME
	owned_map.add("two", 2)
	print(f"{owned.length()} {NAMES.length()} {owned_map.length()} {BY_NAME.length()}\n")
	say("p11")
	return 0
}
