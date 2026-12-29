// Compile-time type introspection for generic code.
//
// `type_of[T]()` describes any type `T` at compile time without runtime shape tables
// or dynamic reflection. `match` on `TypeInfo[T]`, `if info.is[U]()` /
// `info.implements[I]()`, and `for` over `rec.fields()` / `en.cases()` resolve during
// generic specialization into direct, monomorphized machine code.

// Compile-time placeholder carrying an extracted type argument (such as `Elem` in
// `Optional(Elem)` or `List(Elem)`). Inside a `match type_of[T]()` arm, the bound
// name refers to that type directly.
export extern type TypeArg

// Compile-time description of an integer type `T` (`Int8`..`Int`, `UInt8`..`UInt64`).
export extern type IntInfo[T]

// Bit width of this integer type (`8`, `16`, `32`, or `64`).
fn IntInfo[T].bits() UInt { ... }

// Reports whether this integer type is signed (`true` for `Int8`..`Int`, `false` for
// `UInt8`..`UInt64`).
fn IntInfo[T].signed() Bool { ... }

// Widens a signed integer value `v` to `Int`.
fn IntInfo[T].to_int(v T) Int { ... }

// Widens an unsigned integer value `v` to `UInt64`.
fn IntInfo[T].to_uint(v T) UInt64 { ... }

// Narrows a signed `Int` to `T`, returning `null` if `v` is out of range for `T`.
fn IntInfo[T].from_int(v Int) T? { ... }

// Narrows an unsigned `UInt64` to `T`, returning `null` if `v` is out of range for `T`.
fn IntInfo[T].from_uint(v UInt64) T? { ... }

// Compile-time description of a floating-point type `T` (`Float32` or `Float`).
export extern type FloatInfo[T]

// Bit width of this floating-point type (`32` or `64`).
fn FloatInfo[T].bits() UInt { ... }

// Widens a floating-point value `v` to `Float`.
fn FloatInfo[T].to_float(v T) Float { ... }

// Converts a `Float` value to `T` (rounding to `Float32` when `T` is `Float32`).
fn FloatInfo[T].from_float(v Float) T { ... }

// Converts a `Float32` value to `T` (widening to `Float` when `T` is `Float`).
fn FloatInfo[T].from_float32(v Float32) T { ... }

// Compile-time descriptor for one field of record or case payload `R` whose type is
// `F`. Inside `for f in rec.fields()` or `for f in c.fields()`, `f.Type` names the
// field's concrete type `F`.
export extern type Field[R, F]

// Declared name of this field.
fn Field[R, F].name() String { ... }

// Zero-based declaration index of this field.
fn Field[R, F].index() UInt { ... }

// Reports whether this field has a default expression (`= ...`).
fn Field[R, F].has_default() Bool { ... }

// Reports whether this field's type is nullable (`E?`).
fn Field[R, F].is_optional() Bool { ... }

// Borrows this field's value directly from `value`.
fn Field[R, F].get(hold value &R) &F { ... }

// Compile-time iterable over the declared fields of a record or case payload `R`.
export extern type Fields[R]

// Number of declared fields.
fn Fields[R].length() UInt { ... }

// Reports whether there are zero fields.
fn Fields[R].is_empty() Bool { ... }

// Safe partial builder for a record `T`: every field starts absent and is dropped
// automatically if an error occurs before `build()`.
export extern type Partial[T]

// Reports whether field `f` has already been assigned in this partial value.
fn Partial[T].has[F](f Field[T, F]) Bool { ... }

// Assigns `value` to field `f`, dropping any previously assigned value.
fn var Partial[T].set[F](f Field[T, F], value F) Void { ... }

// Reports whether any absent field has a default expression that `build()` would
// evaluate.
fn Partial[T].needs_defaults() Bool { ... }

// Checks that every required field (neither optional nor defaulted) has been assigned,
// without evaluating any field default expressions.
fn Partial[T].validate() Void! { ... }

// Consumes this partial value, evaluates defaults for absent fields in declaration
// order, fills absent optional fields with `null`, and constructs `T` (or returns
// `EBADMSG` for a missing required field).
fn move Partial[T].build() T! { ... }

// Compile-time description of a record type `T`.
export extern type RecordInfo[T]

// Unqualified type name of this record.
fn RecordInfo[T].name() String { ... }

// Number of declared fields in this record.
fn RecordInfo[T].field_count() UInt { ... }

// Compile-time iterable of this record's declared fields.
fn RecordInfo[T].fields() Fields[T] { ... }

// Creates a fresh `Partial[T]` with every field absent.
fn RecordInfo[T].partial() Partial[T] { ... }

// Borrowed view of the payload fields of an active case of enum `T`.
export extern type CasePayload[T]

// Safe partial builder for one case of enum `T`.
export extern type CasePartial[T]

// Reports whether payload field `f` has been assigned in this partial case.
fn CasePartial[T].has[F](f Field[CasePayload[T], F]) Bool { ... }

// Assigns `value` to payload field `f`, dropping any previously assigned value.
fn var CasePartial[T].set[F](f Field[CasePayload[T], F], value F) Void { ... }

// Reports whether any absent payload field has a default expression.
fn CasePartial[T].needs_defaults() Bool { ... }

// Checks that every required payload field has been assigned without running defaults.
fn CasePartial[T].validate() Void! { ... }

// Consumes this partial case and constructs enum `T` (or returns `EBADMSG` for a
// missing required payload field).
fn move CasePartial[T].build() T! { ... }

// Compile-time descriptor for one case of enum `T`.
export extern type Case[T]

// Declared name of this case.
fn Case[T].name() String { ... }

// Zero-based declaration index (tag) of this case.
fn Case[T].index() UInt { ... }

// Number of payload fields carried by this case (`0` for a bare case).
fn Case[T].field_count() UInt { ... }

// Compile-time iterable of this case's payload fields.
fn Case[T].fields() Fields[CasePayload[T]] { ... }

// If `value` is currently this case, returns a borrowed view of its payload fields;
// otherwise returns `null`.
fn Case[T].unwrap(hold value &T) &CasePayload[T]? { ... }

// Constructs a bare (zero-field) case of enum `T`. Calling `build()` on a case with
// payload fields is a compile-time error; use `partial()` instead.
fn Case[T].build() T { ... }

// Creates a fresh `CasePartial[T]` to build a payload case of enum `T`.
fn Case[T].partial() CasePartial[T] { ... }

// Compile-time iterable over the declared cases of an enum `T`.
export extern type Cases[T]

// Number of declared cases.
fn Cases[T].length() UInt { ... }

// Reports whether there are zero cases.
fn Cases[T].is_empty() Bool { ... }

// Compile-time description of an enum type `T`.
export extern type EnumInfo[T]

// Unqualified type name of this enum.
fn EnumInfo[T].name() String { ... }

// Number of declared cases in this enum.
fn EnumInfo[T].case_count() UInt { ... }

// Compile-time iterable of this enum's declared cases.
fn EnumInfo[T].cases() Cases[T] { ... }

// Compile-time structural description of any Manuscript type `T`.
export enum TypeInfo[T] {
	// The unit type `Void`.
	Void
	// The boolean type `Bool`.
	Bool
	// Any signed or unsigned integer type (`Int8`..`Int`, `UInt8`..`UInt64`).
	Int(
		// Numeric width, signedness, and checked conversions for `T`.
		info IntInfo[T]
	)
	// Any floating-point type (`Float32` or `Float`).
	Float(
		// Numeric width and conversions for `T`.
		info FloatInfo[T]
	)
	// The UTF-8 text type `String`.
	String
	// The byte buffer type `Bytes`.
	Bytes
	// A nullable type `Elem?`; matching binds `Elem` as a type in the arm.
	Optional(
		// Element type `Elem` of `Elem?`.
		elem TypeArg
	)
	// A dynamic list `List[Elem]`; matching binds `Elem` as a type in the arm.
	List(
		// Element type `Elem` of `List[Elem]`.
		elem TypeArg
	)
	// A fixed-length array `Array[Elem, length]`; matching binds `Elem` as a type and
	// `length` as `UInt`.
	Array(
		// Element type `Elem` of `Array[Elem, length]`.
		elem TypeArg,
		// Static element count of the array.
		length UInt
	)
	// A hash map `Map[Key, Value]`; matching binds `Key` and `Value` as types in the
	// arm.
	Map(
		// Hashable lookup key type bound as a type parameter inside the match arm.
		key TypeArg,
		// Value type `Value` of `Map[Key, Value]`.
		value TypeArg
	)
	// A hash set `Set[Elem]`; matching binds `Elem` as a type in the arm.
	Set(
		// Element type `Elem` of `Set[Elem]`.
		elem TypeArg
	)
	// A shared reference-counted value `Shared[Elem]`; matching binds `Elem` as a type
	// in the arm.
	Shared(
		// Element type `Elem` of `Shared[Elem]`.
		elem TypeArg
	)
	// A non-opaque `type` declaration whose declared fields and partial builder can be
	// inspected through `info`.
	Record(
		// Compile-time record descriptor for `T`.
		info RecordInfo[T]
	)
	// A named `enum` alternative.
	Enum(
		// Compile-time enum descriptor for `T`.
		info EnumInfo[T]
	)
	// Any callable `fn(...) ...` closure or function-reference type (not inspectable by
	// parameter or return types).
	Function
	// Any dynamic interface view type dispatched via vtable; use `info.implements[I]()`
	// to test whether a concrete type satisfies a specific interface.
	Interface
	// An `opaque` type, runtime handle, or raw C pointer type.
	Opaque(
		// Unqualified name of the opaque type.
		name String
	)
}

// Returns the unqualified display name of `T`.
fn TypeInfo[T].name() String { ... }

// Returns the in-memory byte size of a value of type `T`.
fn TypeInfo[T].size() UInt { ... }

// Compile-time check whether `T` is identically `U`. Inside an `if info.is[U]()`
// branch, `T` is narrowed to `U`.
fn TypeInfo[T].is[U]() Bool { ... }

// Compile-time check whether `T` implements interface `I`. Inside an
// `if info.implements[I]()` branch, `T` gains the bound `I`.
fn TypeInfo[T].implements[I]() Bool { ... }

// Returns the compile-time `TypeInfo[T]` describing `T`.
export fn type_of[T]() TypeInfo[T] { ... }

// Emits a compile-time error with `message` if this branch is reached during generic
// specialization. Unreachable arms of `match type_of[T]()` or `if info.is[U]()` do
// not trigger `compile_error`.
export fn compile_error(message &String) Never { ... }
