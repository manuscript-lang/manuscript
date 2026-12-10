import Prelude
open Ms
/-- Generated from `ms build find.ms --emit mir`: block b1(lo, hi) with fuel. -/
def find_b1 (xs : Array Int) (v : Int) : Nat → Nat → Nat → M Nat
  | 0, _, _ => none
  | fuel+1, lo, hi =>
    if lo < hi then do
      let d := usubW hi lo
      let h ← udivChk d 2
      let mid ← uaddChk lo h
      let x ← listGet xs (u2i mid)
      if x < v then do
        let lo' ← uaddChk mid 1
        find_b1 xs v fuel lo' hi
      else find_b1 xs v fuel lo mid
    else pure lo
def find (xs : Array Int) (v : Int) (fuel : Nat) : M Nat := find_b1 xs v fuel 0 xs.size

#eval repr (find #[1,3,5] 3 10)
#eval repr (find #[1,3,5] 4 10)
#eval repr (find #[1,3,5] 9 10)
