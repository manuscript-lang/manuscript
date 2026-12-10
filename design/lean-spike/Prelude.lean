/-! MIR prelude (spike): outcomes, checked operations, list reads. -/
namespace Ms
inductive Out (α : Type) | ok (a : α) | fault
deriving instance Repr for Out
abbrev M (α : Type) := Option (Out α)   -- none = out of fuel

@[inline] def pure' (a : α) : M α := some (.ok a)
@[inline] def bind' (m : M α) (f : α → M β) : M β :=
  match m with
  | none => none
  | some .fault => some .fault
  | some (.ok a) => f a
instance : Monad M where
  pure := pure'
  bind := bind'

def U64 : Nat := 2 ^ 64
def uaddChk (a b : Nat) : M Nat := if a + b < U64 then pure (a + b) else some .fault
def usubW (a b : Nat) : Nat := (a + U64 - b) % U64            -- isub on uint64 wraps
def udivChk (a b : Nat) : M Nat := if b = 0 then some .fault else pure (a / b)
def u2i (a : Nat) : Int := if a < 2 ^ 63 then (a : Int) else (a : Int) - U64   -- conv uint64 -> int
def listGet (xs : Array Int) (i : Int) : M Int :=
  if h : 0 ≤ i ∧ i.toNat < xs.size then pure xs[i.toNat] else some .fault
end Ms

namespace Ms
theorem bind_ok (a : α) (f : α → M β) : (pure' a >>= f : M β) = f a := rfl
theorem uaddChk_ok {a b : Nat} (h : a + b < U64) : uaddChk a b = some (.ok (a + b)) := by
  unfold uaddChk; simp [h, pure, Pure.pure, pure']
theorem udivChk_ok {a b : Nat} (h : b ≠ 0) : udivChk a b = some (.ok (a / b)) := by
  unfold udivChk; simp [h, pure, Pure.pure, pure']
theorem listGet_ok {xs : Array Int} {i : Nat} (h : i < xs.size) :
    listGet xs (i : Int) = some (.ok xs[i]) := by
  unfold listGet; simp [h, pure, Pure.pure, pure']
theorem u2i_small {a : Nat} (h : a < 2 ^ 63) : u2i a = (a : Int) := by
  unfold u2i; simp [h]
end Ms

namespace Ms
def listLen (xs : Array Int) : Int := xs.size
def i2u (a : Int) : Nat := (a % (U64 : Int)).toNat
def usubChk (a b : Nat) : M Nat := if b ≤ a then pure (a - b) else some .fault
def umulChk (a b : Nat) : M Nat := if a * b < U64 then pure (a * b) else some .fault
def uaddW (a b : Nat) : Nat := (a + b) % U64
def umulW (a b : Nat) : Nat := (a * b) % U64
def uremChk (a b : Nat) : M Nat := if b = 0 then some .fault else pure (a % b)
def I64 : Int := 2 ^ 63
def inRange (z : Int) : Bool := decide (-I64 ≤ z ∧ z < I64)
def iaddChk (a b : Int) : M Int := if inRange (a + b) then pure (a + b) else some .fault
def isubChk (a b : Int) : M Int := if inRange (a - b) then pure (a - b) else some .fault
def imulChk (a b : Int) : M Int := if inRange (a * b) then pure (a * b) else some .fault
def sdivChk (a b : Int) : M Int := if b = 0 ∨ ¬ inRange (a / b) then some .fault else pure (Int.tdiv a b)
def sremChk (a b : Int) : M Int := if b = 0 then some .fault else pure (Int.tmod a b)
end Ms
