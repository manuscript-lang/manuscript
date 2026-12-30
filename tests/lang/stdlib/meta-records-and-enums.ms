// conform: tags=stdlib,generics,tier-stdlib
// conform: phase=test
import (
	compile_error, type_of from "@std/meta.ms",
	expect_equal, expect_false, expect_true, fail from "@std/test/test.ms",
)

type Empty { }

type User {
	name String
	age Int = 18
	next_age Int = age + 1
	bio String?
}

type Team {
	title String
	lead User
	tags List[String]
}

type Node {
	value Int
	next Node?
}

enum Shape {
	Point
	Circle(radius Int, label String?)
	Rect(w, h Int, note String?)
}

enum Expr {
	Lit(n Int)
	Add(left, right Expr)
}

// Generic field summary using RecordInfo + for f in rec.fields()
fn record_schema[T]() String {
	match type_of[T]() {
		Record(rec) => {
			var parts List[String] = []
			for f in rec.fields() {
				parts.append(
					f"{f.index()}:{f.name()}:{type_of[f.Type]().name()}:def={f.has_default()}:opt={f.is_optional()}"
				)
			}
			return f"{rec.name()}({rec.fields().length()},empty={rec.fields().is_empty()}):{parts.join(",")}"
		}
		_ => compile_error("record_schema requires a record")
	}
}

// Generic enum schema using EnumInfo + for c in en.cases()
fn enum_schema[T]() String {
	match type_of[T]() {
		Enum(en) => {
			var parts List[String] = []

			for c in en.cases() {
				var fparts List[String] = []
				for f in c.fields() {
					fparts.append(f"{f.name()}:{type_of[f.Type]().name()}")
				}
				parts.append(
					f"{c.index()}:{c.name()}({c.field_count()})[{fparts.join(",")}]"
				)
			}

			return f"{en.name()}({en.cases().length()},empty={en.cases().is_empty()}):{parts.join(";")}"
		}
		_ => compile_error("enum_schema requires an enum")
	}
}

// Generic recursive serializer written purely with @std/meta.ms
fn serialize[T](value &T) String {
	match type_of[T]() {
		Void => return "void"
		Bool => {
			if value {
				return "true"
			}
			return "false"
		}
		Int(n) => {
			if n.signed() {
				return f"{n.to_int(value)}"
			}
			return f"{n.to_uint(value)}"
		}
		Float(f) => return f"{f.to_float(value)}"
		String => return f"\"{value}\""
		Optional(Elem) => {
			if value != null {
				return serialize[Elem](value)
			}
			return "null"
		}
		List(Elem) => {
			var items List[String] = []
			for item in value {
				items.append(serialize[Elem](item))
			}
			return f"[{items.join(",")}]"
		}
		Record(rec) => {
			var fields List[String] = []
			for f in rec.fields() {
				fields.append(f"{f.name()}={serialize[f.Type](f.get(value))}")
			}
			return f"{rec.name()}\{{fields.join(",")}\}"
		}
		Enum(en) => {
			for c in en.cases() {
				payload := c.unwrap(value)

				if payload != null {
					if c.field_count() == 0 {
						return c.name()
					}

					var fields List[String] = []
					for f in c.fields() {
						fields.append(f"{f.name()}={serialize[f.Type](f.get(payload))}")
					}
					return f"{c.name()}({fields.join(",")})"
				}
			}

			return "?"
		}
		_ => compile_error("unsupported type in serialize")
	}
}

// Generic decoder from a flat key->string map for records & primitives
fn decode_prim[T](raw &String) T! {
	match type_of[T]() {
		Bool => return ok(raw == "true")
		Int(n) => {
			if raw == "42" {
				v := n.from_int(42)
				if v != null {
					return ok(v)
				}
			}

			if raw == "10" {
				v := n.from_int(10)
				if v != null {
					return ok(v)
				}
			}

			if raw == "20" {
				v := n.from_int(20)
				if v != null {
					return ok(v)
				}
			}

			if raw == "7" {
				v := n.from_int(7)
				if v != null {
					return ok(v)
				}
			}

			return error(Error("bad int", kind: "EBADMSG"))
		}
		String => return ok(raw.clone())
		Optional(Elem) => {
			if raw == "null" {
				return ok(null)
			}
			return ok(decode_prim[Elem](raw)?)
		}
		_ => compile_error("unsupported primitive")
	}
}

fn decode_record[T](entries &Map[String, String]) T! {
	match type_of[T]() {
		Record(rec) => {
			var p = rec.partial()

			for f in rec.fields() {
				raw := entries.get(f.name())

				if raw != null {
					v := decode_prim[f.Type](raw)?
					p.set(f, v)
				}
			}

			return p.build()
		}
		_ => compile_error("decode_record requires a record")
	}
}

// Build a bare or payload enum case generically via Case.build() and Case.partial()
fn decode_enum[T](case_name &String, entries &Map[String, String]) T! {
	match type_of[T]() {
		Enum(en) => {
			for c in en.cases() {
				if c.name() == case_name {
					if c.field_count() == 0 {
						return ok(c.build())
					}

					var cp = c.partial()

					for f in c.fields() {
						raw := entries.get(f.name())

						if raw != null {
							v := decode_prim[f.Type](raw)?
							cp.set(f, v)
						}
					}

					return cp.build()
				}
			}

			return error(Error("unknown case", kind: "EBADMSG"))
		}
		_ => compile_error("decode_enum requires an enum")
	}
}

// Exercise Partial.has, overwrite (dropping prior owned value), needs_defaults,
// validate
fn exercise_partial_state[T](overwrite_second Bool) T! {
	match type_of[T]() {
		Record(rec) => {
			var p = rec.partial()

			for f in rec.fields() {
				if f.name() == "name" {
					expect_false(p.has(f))?

					if type_of[f.Type]().is[String]() {
						p.set(f, "first-owned-string")
						expect_true(p.has(f))?
						if overwrite_second {
							p.set(f, "second-owned-string")
						}
					}
				}
			}

			expect_true(p.needs_defaults())?
			p.validate()?
			return p.build()
		}
		_ => compile_error("expected record")
	}
}

// Exercise CasePartial.has, overwrite, needs_defaults, validate
fn exercise_case_partial[T](want_case &String, provide_label Bool) T! {
	match type_of[T]() {
		Enum(en) => {
			for c in en.cases() {
				if c.name() == want_case and c.field_count() > 0 {
					var cp = c.partial()

					for f in c.fields() {
						if f.name() == "radius" {
							if type_of[f.Type]().is[Int]() {
								expect_false(cp.has(f))?
								cp.set(f, 5)
								expect_true(cp.has(f))?
								cp.set(f, 9)
							}
						}

						if f.name() == "label" and provide_label {
							if type_of[f.Type]().is[String?]() {
								cp.set(f, "old-label")
								cp.set(f, "final-label")
							}
						}
					}

					expect_false(cp.needs_defaults())?
					cp.validate()?
					return cp.build()
				}
			}

			return error(Error("unknown case", kind: "EBADMSG"))
		}
		_ => compile_error("expected enum")
	}
}

test "RecordInfo and EnumInfo schemas" {
	expect_equal(record_schema[Empty](), "Empty(0,empty=true):")?
	expect_equal(
		record_schema[User](),
		"User(4,empty=false):0:name:String:def=false:opt=false,1:age:Int:def=true:opt=false,2:next_age:Int:def=true:opt=false,3:bio:String?:def=false:opt=true",
	)?
	expect_equal(
		enum_schema[Shape](),
		"Shape(3,empty=false):0:Point(0)[];1:Circle(2)[radius:Int,label:String?];2:Rect(3)[w:Int,h:Int,note:String?]",
	)?
}

test "Generic recursive serializer handles records, enums, lists, optionals, recursive types" {
	expect_equal(serialize(Empty()), "Empty{}")?

	u := User(name: "Ada", age: 36, bio: "math")
	expect_equal(serialize(u), "User{name=\"Ada\",age=36,next_age=37,bio=\"math\"}")?

	t := Team(title: "Core", lead: User(name: "Grace"), tags: ["fast", "safe"])
	expect_equal(
		serialize(t),
		"Team{title=\"Core\",lead=User{name=\"Grace\",age=18,next_age=19,bio=null},tags=[\"fast\",\"safe\"]}",
	)?

	n := Node(value: 1, next: Node(value: 2, next: null))
	expect_equal(serialize(n), "Node{value=1,next=Node{value=2,next=null}}")?
	expect_equal(serialize(Shape.Point), "Point")?
	expect_equal(
		serialize(Shape.Circle(radius: 5, label: "big")),
		"Circle(radius=5,label=\"big\")"
	)?
	expect_equal(
		serialize(Shape.Rect(w: 3, h: 4, note: null)), "Rect(w=3,h=4,note=null)"
	)?

	e := Expr.Add(
		left: Expr.Lit(n: 2),
		right: Expr.Add(left: Expr.Lit(n: 3), right: Expr.Lit(n: 4))
	)
	expect_equal(
		serialize(e), "Add(left=Lit(n=2),right=Add(left=Lit(n=3),right=Lit(n=4)))"
	)?
}

test "Partial record builder handles defaults, dependent defaults, optionals, overwrites, and missing required fields" {
	// Empty record builds with no fields
	empty_res := decode_record[Empty](Map[String, String]())?
	expect_equal(serialize(empty_res), "Empty{}")?

	// Defaults + dependent default (age=18 => next_age=19) + absent optional bio=null
	u1 := decode_record[User]({"name": "Ada"})?
	expect_equal(u1.name, "Ada")?
	expect_equal(u1.age, 18)?
	expect_equal(u1.next_age, 19)?
	expect_equal(u1.bio, null)?

	// Overriding age=42 => dependent default next_age=43; explicit bio
	u2 := decode_record[User]({"name": "Alan", "age": "42", "bio": "enigma"})?
	expect_equal(u2.name, "Alan")?
	expect_equal(u2.age, 42)?
	expect_equal(u2.next_age, 43)?
	expect_equal(u2.bio, "enigma")?

	// Explicit null for optional field
	u3 := decode_record[User]({"name": "Grace", "bio": "null"})?
	expect_equal(u3.bio, null)?

	// Missing required field returns EBADMSG and cleanly drops earlier owned fields
	// (bio)
	missing := decode_record[User]({"bio": "owned-string-that-must-drop"})

	match missing {
		ok(_) => fail("expected EBADMSG for missing required field")?
		error(err) => expect_equal(err.kind, "EBADMSG")?
	}

	// Overwrite + has + needs_defaults + validate
	u4 := exercise_partial_state[User](true)?
	expect_equal(u4.name, "second-owned-string")?
	expect_equal(u4.age, 18)?
	expect_equal(u4.next_age, 19)?
}

test "Case.build and CasePartial handle bare cases, payload optionals, overwrites, and missing fields" {
	p := decode_enum[Shape]("Point", Map[String, String]())?
	expect_equal(serialize(p), "Point")?

	c1 := decode_enum[Shape]("Circle", {"radius": "10"})?
	expect_equal(serialize(c1), "Circle(radius=10,label=null)")?

	c2 := decode_enum[Shape]("Circle", {"radius": "20", "label": "ring"})?
	expect_equal(serialize(c2), "Circle(radius=20,label=\"ring\")")?

	r1 := decode_enum[Shape]("Rect", {"w": "7", "h": "10"})?
	expect_equal(serialize(r1), "Rect(w=7,h=10,note=null)")?

	// Missing required field h drops owned note cleanly and returns EBADMSG
	bad := decode_enum[Shape]("Rect", {"w": "7", "note": "must-drop-on-error"})

	match bad {
		ok(_) => fail("expected EBADMSG for missing case payload field")?
		error(err) => expect_equal(err.kind, "EBADMSG")?
	}

	// CasePartial has / overwrite / needs_defaults / validate
	c3 := exercise_case_partial[Shape]("Circle", false)?
	expect_equal(serialize(c3), "Circle(radius=9,label=null)")?

	c4 := exercise_case_partial[Shape]("Circle", true)?
	expect_equal(serialize(c4), "Circle(radius=9,label=\"final-label\")")?
}
