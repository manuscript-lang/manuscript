/-
  Manuscript.Types: Formal representation of Manuscript MIR types, integer bounds,
  structured addresses, and runtime values for all 22 MirTyKinds.
-/

namespace Manuscript

/-- Exact correspondence to `MirTyKind` in `src/compiler/mir/mir.h`. -/
inductive MirTyKind where
  | void
  | bool
  | int      -- signed 64-bit (`Int`)
  | float    -- IEEE-754 f64 (`Float`)
  | int8
  | int16
  | int32
  | float32  -- IEEE-754 f32 (`Float32`)
  | uint8
  | uint16
  | uint32
  | uint64
  | str
  | ptr
  | type
  | alternative
  | obj
  | fn
  | iface
  | array
  | ref
  | vec
  deriving Repr, DecidableEq, Inhabited

namespace MirTyKind

def isSignedInt : MirTyKind → Bool
  | .int8 | .int16 | .int32 | .int => true
  | _ => false

def isUnsignedInt : MirTyKind → Bool
  | .uint8 | .uint16 | .uint32 | .uint64 => true
  | _ => false

def isInt (k : MirTyKind) : Bool :=
  k.isSignedInt || k.isUnsignedInt

def isFloat : MirTyKind → Bool
  | .float | .float32 => true
  | _ => false

def bitWidth : MirTyKind → Nat
  | .bool => 1
  | .int8 | .uint8 => 8
  | .int16 | .uint16 => 16
  | .int32 | .uint32 | .float32 => 32
  | .int | .uint64 | .float | .ptr => 64
  | _ => 64

/-- Minimum representable integer value for a MIR integer type (exact match to `mir_narrow_range`). -/
def intMin : MirTyKind → Int
  | .int8 => -128
  | .int16 => -32768
  | .int32 => -2147483648
  | .int => -9223372036854775808
  | .uint8 | .uint16 | .uint32 | .uint64 => 0
  | _ => -9223372036854775808

/-- Maximum representable integer value for a MIR integer type (exact match to `mir_narrow_range`). -/
def intMax : MirTyKind → Int
  | .int8 => 127
  | .int16 => 32767
  | .int32 => 2147483647
  | .int => 9223372036854775807
  | .uint8 => 255
  | .uint16 => 65535
  | .uint32 => 4294967295
  | .uint64 => 18446744073709551615
  | _ => 9223372036854775807

/-- Predicate stating that mathematical integer `x` fits in `ty`. -/
def inRange (ty : MirTyKind) (x : Int) : Prop :=
  ty.intMin ≤ x ∧ x ≤ ty.intMax

instance (ty : MirTyKind) (x : Int) : Decidable (ty.inRange x) :=
  inferInstanceAs (Decidable (ty.intMin ≤ x ∧ x ≤ ty.intMax))

def inRangeBool (ty : MirTyKind) (x : Int) : Bool :=
  decide (ty.intMin ≤ x ∧ x ≤ ty.intMax)

/-- Two's-complement / modular wrapping into `ty`'s range. -/
def wrap (ty : MirTyKind) (x : Int) : Int :=
  let m : Int := (2 : Int) ^ ty.bitWidth
  let r := x % m
  let r := if r < 0 then r + m else r
  if ty.isSignedInt then
    let half : Int := (2 : Int) ^ (ty.bitWidth - 1)
    if r ≥ half then r - m else r
  else
    r

/-- Reinterpret an integer's low 64 bits as an unsigned 64-bit natural (for bitwise ops). -/
def toU64 (x : Int) : UInt64 :=
  let m : Int := (2 : Int) ^ 64
  let r := x % m
  let r := if r < 0 then r + m else r
  UInt64.ofNat r.toNat

/-- Convert a UInt64 back into `ty`'s signed or unsigned representation. -/
def ofU64 (ty : MirTyKind) (u : UInt64) : Int :=
  ty.wrap (Int.ofNat u.toNat)

end MirTyKind

/-- Structured pointer projection segment (representation-aware memory paths). -/
inductive PathSeg where
  | field (idx : Nat)                 -- `PtrField MI_FIELD` (record field)
  | altField (caseIdx fieldIdx : Nat) -- `PtrField MI_ALTFIELD` (alternative case field)
  | capture (idx : Nat)               -- `PtrField MI_IDX` (closure capture)
  | byteOffset (delta : Int)          -- `PtrAdd` (byte/element offset)
  deriving Repr, DecidableEq, Inhabited

/-- Structured memory address: either null or an allocation id with a projection path. -/
inductive Addr where
  | null
  | loc (allocId : Nat) (path : List PathSeg)
  deriving Repr, DecidableEq, Inhabited

namespace Addr

def extend (a : Addr) (seg : PathSeg) : Addr :=
  match a with
  | .null => .null
  | .loc id p => .loc id (p ++ [seg])

def addOffset (a : Addr) (delta : Int) : Addr :=
  if delta == 0 then a
  else match a with
  | .null => .null
  | .loc id p =>
    match p.reverse with
    | .byteOffset prev :: rest =>
      let combined := prev + delta
      if combined == 0 then .loc id rest.reverse
      else .loc id (rest.reverse ++ [.byteOffset combined])
    | _ => .loc id (p ++ [.byteOffset delta])

def isNull : Addr → Bool
  | .null => true
  | .loc _ _ => false

end Addr

/-- Runtime value universe for Manuscript MIR. -/
inductive Val where
  | void
  | bool (b : Bool)
  | int (ty : MirTyKind) (v : Int)
  | float (is32 : Bool) (v : Float)
  | str (bytes : List UInt8)
  | addr (a : Addr)
  | record (typeId : Nat) (fields : List Val)
  | alt (altId : Nat) (tag : Nat) (fields : List Val)
  | array (elems : List Val)
  | vec (laneTy : MirTyKind) (lanes : List Val)
  | closure (funcId : Nat) (captures : List Val)
  | iface (vtableId : Nat) (payload : Val)
  | funcAddr (funcId : Nat)
  | typeDesc (tyId : Nat) (isShape : Bool)
  | obj (kind : String) (handle : Nat) (data : List Val)
  | undef
  deriving Inhabited

namespace Val

def i64 (v : Int) : Val := .int .int v
def u64 (v : Int) : Val := .int .uint64 v
def i32 (v : Int) : Val := .int .int32 v
def u32 (v : Int) : Val := .int .uint32 v
def i16 (v : Int) : Val := .int .int16 v
def u16 (v : Int) : Val := .int .uint16 v
def i8  (v : Int) : Val := .int .int8 v
def u8  (v : Int) : Val := .int .uint8 v

def ofString (s : String) : Val :=
  .str s.toUTF8.toList

def asBool? : Val → Option Bool
  | .bool b => some b
  | _ => none

def asInt? : Val → Option (MirTyKind × Int)
  | .int ty v => some (ty, v)
  | .bool b => some (.bool, if b then 1 else 0)
  | _ => none

def asIntVal? : Val → Option Int
  | .int _ v => some v
  | .bool b => some (if b then 1 else 0)
  | _ => none

def asFloat? : Val → Option (Bool × Float)
  | .float is32 v => some (is32, v)
  | _ => none

def asAddr? : Val → Option Addr
  | .addr a => some a
  | .int _ 0 => some .null
  | _ => none

def asStr? : Val → Option (List UInt8)
  | .str bs => some bs
  | _ => none

/-- Default zero/empty value for a `MirTyKind`. -/
def defaultOf : MirTyKind → Val
  | .void => .void
  | .bool => .bool false
  | .int => .int .int 0
  | .int8 => .int .int8 0
  | .int16 => .int .int16 0
  | .int32 => .int .int32 0
  | .uint8 => .int .uint8 0
  | .uint16 => .int .uint16 0
  | .uint32 => .int .uint32 0
  | .uint64 => .int .uint64 0
  | .float => .float false 0.0
  | .float32 => .float true 0.0
  | .str => .str []
  | .ptr | .ref => .addr .null
  | _ => .undef

/-- Structural equality on MIR values (handles NaN as false, matching Manuscript `==`). -/
partial def beqVal : Val → Val → Bool
  | .void, .void => true
  | .bool a, .bool b => a == b
  | .int _ a, .int _ b => a == b
  | .float _ a, .float _ b => a == b
  | .str a, .str b => a == b
  | .addr a, .addr b => a == b
  | .record t1 f1, .record t2 f2 => t1 == t2 && beqList f1 f2
  | .alt a1 k1 f1, .alt a2 k2 f2 => a1 == a2 && k1 == k2 && beqList f1 f2
  | .array e1, .array e2 => beqList e1 e2
  | .vec t1 l1, .vec t2 l2 => t1 == t2 && beqList l1 l2
  | .closure f1 c1, .closure f2 c2 => f1 == f2 && beqList c1 c2
  | .iface v1 p1, .iface v2 p2 => v1 == v2 && beqVal p1 p2
  | .funcAddr f1, .funcAddr f2 => f1 == f2
  | .typeDesc t1 s1, .typeDesc t2 s2 => t1 == t2 && s1 == s2
  | .obj k1 h1 d1, .obj k2 h2 d2 => k1 == k2 && h1 == h2 && beqList d1 d2
  | .undef, .undef => true
  | _, _ => false
where
  beqList : List Val → List Val → Bool
    | [], [] => true
    | x :: xs, y :: ys => beqVal x y && beqList xs ys
    | _, _ => false

instance : BEq Val := ⟨beqVal⟩

/-- List helper: update element at index `i`, extending with `.undef` if needed. -/
def listSet (xs : List Val) (i : Nat) (v : Val) : List Val :=
  match xs, i with
  | [], 0 => [v]
  | [], n + 1 => .undef :: listSet [] n v
  | _ :: rest, 0 => v :: rest
  | x :: rest, n + 1 => x :: listSet rest n v

end Val

end Manuscript
