// conform: tags=stdlib,generics,tier-stdlib
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	compile_error, type_of from "@std/meta.ms",
	Shared, shared from "@std/shared.ms",
	expect_equal from "@std/test/test.ms",
)

interface Greetable {
	fn greet() String
}

type Person {
	name String
	age Int
}

fn Person.greet() String {
	return f"hello {self.name}"
}

enum Color {
	Red
	Rgb(r, g, b UInt8)
}

opaque type Token {
	raw Int
}

fn classify[T]() String {
	match type_of[T]() {
		Void => return "void"
		Bool => return "bool"
		Int(n) => return f"int:{n.bits()}:{n.signed()}"
		Float(f) => return f"float:{f.bits()}"
		String => return "string"
		Bytes => return "bytes"
		Optional(Elem) => return f"opt<{classify[Elem]()}>"
		List(Elem) => return f"list<{classify[Elem]()}>"
		Array(Elem, len) => return f"array<{classify[Elem]()},{len}>"
		Map(Key, Val) => return f"map<{classify[Key]()},{classify[Val]()}>"
		Set(Elem) => return f"set<{classify[Elem]()}>"
		Shared(Elem) => return f"shared<{classify[Elem]()}>"
		Record(rec) => return f"record:{rec.name()}:{rec.field_count()}"
		Enum(en) => return f"enum:{en.name()}:{en.case_count()}"
		Function => return "fn"
		Interface => return "iface"
		Opaque(name) => return f"opaque:{name}"
	}
}

fn type_label[T]() String {
	info := type_of[T]()
	return info.name()
}

fn type_bytes[T]() UInt {
	return type_of[T]().size()
}

fn format_or_greet[T](value &T) String {
	info := type_of[T]()
	if info.is[String]() {
		return f"str:{value}"
	}
	if info.implements[Greetable]() {
		return f"greet:{value.greet()}"
	}

	return f"other:{info.name()}"
}

fn only_string_early[T](value &T) String {
	info := type_of[T]()
	if not info.is[String]() {
		return "not-string"
	}

	return value + "!"
}

fn widen_int[T](v T) Int {
	match type_of[T]() {
		Int(n) => return n.to_int(v)
		_ => compile_error("widen_int requires an integer type")
	}
}

fn widen_uint[T](v T) UInt64 {
	match type_of[T]() {
		Int(n) => return n.to_uint(v)
		_ => compile_error("widen_uint requires an integer type")
	}
}

fn narrow_from_int[T](v Int) T? {
	match type_of[T]() {
		Int(n) => return n.from_int(v)
		_ => compile_error("narrow_from_int requires an integer type")
	}
}

fn narrow_from_uint[T](v UInt64) T? {
	match type_of[T]() {
		Int(n) => return n.from_uint(v)
		_ => compile_error("narrow_from_uint requires an integer type")
	}
}

fn roundtrip_float[T](v Float) Float {
	match type_of[T]() {
		Float(f) => {
			narrowed := f.from_float(v)
			return f.to_float(narrowed)
		}
		_ => compile_error("roundtrip_float requires a float type")
	}
}

fn from_f32_to_f64[T](v Float32) Float {
	match type_of[T]() {
		Float(f) => return f.to_float(f.from_float32(v))
		_ => compile_error("from_f32_to_f64 requires a float type")
	}
}

fn describe_value[T](value &T) String {
	match type_of[T]() {
		Bool => {
			if value {
				return "yes"
			}
			return "no"
		}
		String => return f"text({value.length()})"
		Optional(Elem) => {
			if value != null {
				return f"some({describe_value[Elem](value)})"
			}
			return "null"
		}
		List(Elem) => {
			var out = "["
			var first = true

			for item in value {
				if not first {
					out += ","
				}
				first = false
				out += describe_value[Elem](item)
			}

			return out + "]"
		}
		Map(Key, Val) => {
			var count = 0

			for entry in value {
				void entry
				count += 1
			}

			return f"map({count})"
		}
		Set(Elem) => {
			var count = 0

			for item in value {
				void item
				count += 1
			}

			return f"set({count})"
		}
		Shared(Elem) => return f"shared({describe_value[Elem](value.get())})"
		_ => return type_of[T]().name()
	}
}

test "TypeInfo classifies every Manuscript type kind" {
	expect_equal(classify[Void](), "void")?
	expect_equal(classify[Bool](), "bool")?
	expect_equal(classify[Int8](), "int:8:true")?
	expect_equal(classify[Int16](), "int:16:true")?
	expect_equal(classify[Int32](), "int:32:true")?
	expect_equal(classify[Int](), "int:64:true")?
	expect_equal(classify[UInt8](), "int:8:false")?
	expect_equal(classify[UInt16](), "int:16:false")?
	expect_equal(classify[UInt32](), "int:32:false")?
	expect_equal(classify[UInt64](), "int:64:false")?
	expect_equal(classify[Float32](), "float:32")?
	expect_equal(classify[Float](), "float:64")?
	expect_equal(classify[String](), "string")?
	expect_equal(classify[Bytes](), "bytes")?
	expect_equal(classify[Int?](), "opt<int:64:true>")?
	expect_equal(classify[List[String]](), "list<string>")?
	expect_equal(classify[Array[Int32, 4]](), "array<int:32:true,4>")?
	expect_equal(classify[Map[String, Bool]](), "map<string,bool>")?
	expect_equal(classify[Set[Int]](), "set<int:64:true>")?
	expect_equal(classify[Shared[String]](), "shared<string>")?
	expect_equal(classify[Person](), "record:Person:2")?
	expect_equal(classify[Color](), "enum:Color:2")?
	expect_equal(classify[fn(Int) Bool](), "fn")?
	expect_equal(classify[Greetable](), "iface")?
	expect_equal(classify[Token](), "opaque:Token")?
	expect_equal(classify[Ptr[Int]](), "opaque:Ptr")?
}

test "TypeInfo name, size, is, and implements refinements" {
	expect_equal(type_label[Int](), "Int")?
	expect_equal(type_label[String?](), "String?")?
	expect_equal(type_label[List[Person]](), "List[Person]")?
	expect_equal(type_bytes[Void](), 0)?
	expect_equal(type_bytes[Int8](), 1)?
	expect_equal(type_bytes[Int32](), 4)?
	expect_equal(type_bytes[Int](), 8)?
	expect_equal(format_or_greet("hi"), "str:hi")?
	expect_equal(format_or_greet(Person(name: "Ada", age: 36)), "greet:hello Ada")?
	expect_equal(format_or_greet(42), "other:Int")?
	expect_equal(only_string_early("ok"), "ok!")?
	expect_equal(only_string_early(99), "not-string")?
}

test "IntInfo and FloatInfo checked widening and narrowing" {
	i8 Int8 := -12
	expect_equal(widen_int(i8), -12)?

	u16 UInt16 := 500
	expect_equal(widen_uint(u16), 500)?
	expect_equal(narrow_from_int[Int8](127), 127)?
	expect_equal(narrow_from_int[Int8](-128), -128)?
	expect_equal(narrow_from_int[Int8](128), null)?
	expect_equal(narrow_from_int[Int8](-129), null)?
	expect_equal(narrow_from_int[UInt8](0), 0)?
	expect_equal(narrow_from_int[UInt8](255), 255)?
	expect_equal(narrow_from_int[UInt8](-1), null)?
	expect_equal(narrow_from_int[UInt8](256), null)?
	expect_equal(narrow_from_int[UInt64](-1), null)?
	expect_equal(narrow_from_int[UInt64](42), 42)?
	expect_equal(narrow_from_uint[UInt8](255), 255)?
	expect_equal(narrow_from_uint[UInt8](256), null)?
	expect_equal(narrow_from_uint[Int8](127), 127)?
	expect_equal(narrow_from_uint[Int8](128), null)?
	expect_equal(roundtrip_float[Float](3.25), 3.25)?
	expect_equal(roundtrip_float[Float32](1.5), 1.5)?

	f32 Float32 := 2.5
	expect_equal(from_f32_to_f64[Float](f32), 2.5)?
	expect_equal(from_f32_to_f64[Float32](f32), 2.5)?
}

test "TypeInfo match refines Bool, String, Optional, List, Map, Set, Shared" {
	expect_equal(describe_value(true), "yes")?
	expect_equal(describe_value(false), "no")?
	expect_equal(describe_value("hello"), "text(5)")?

	present String? := "abc"
	absent String? := null
	expect_equal(describe_value(present), "some(text(3))")?
	expect_equal(describe_value(absent), "null")?
	expect_equal(describe_value(["a", "bb"]), "[text(1),text(2)]")?
	expect_equal(describe_value({"a": 1, "b": 2}), "map(2)")?
	expect_equal(describe_value(Set([1, 2, 3])), "set(3)")?

	s := shared("yo")
	expect_equal(describe_value(s), "shared(text(2))")?
}
