import Prelude
open Ms

-- skipped main: a value type is not modeled

mutual
def find_b0 (fuel : Nat) (v0 : Array Int) (v1 : Int) : M Nat :=
  match fuel with
  | 0 => none
  | fuel+1 => do
    let v2 : Nat := 0
    let v3 := listLen v0
    let v4 := i2u v3
    find_b1 fuel v0 v1 v2 v4
def find_b1 (fuel : Nat) (v0 : Array Int) (v1 : Int) (v9 : Nat) (v10 : Nat) : M Nat :=
  match fuel with
  | 0 => none
  | fuel+1 => do
    let v11 := decide (v9 < v10)
    if v11 then
      find_b2 fuel v0 v1 v9 v10
    else
      find_b8 fuel v9
def find_b2 (fuel : Nat) (v0 : Array Int) (v1 : Int) (v9 : Nat) (v10 : Nat) : M Nat :=
  match fuel with
  | 0 => none
  | fuel+1 => do
    let v12 := usubW v10 v9
    let v17 : Nat := 2
    let v18 ← udivChk v12 v17
    find_b3 fuel v0 v1 v9 v10 v18
def find_b3 (fuel : Nat) (v0 : Array Int) (v1 : Int) (v9 : Nat) (v10 : Nat) (v18 : Nat) : M Nat :=
  match fuel with
  | 0 => none
  | fuel+1 => do
    let v23 ← uaddChk v9 v18
    find_b4 fuel v0 v1 v9 v10 v23
def find_b4 (fuel : Nat) (v0 : Array Int) (v1 : Int) (v9 : Nat) (v10 : Nat) (v23 : Nat) : M Nat :=
  match fuel with
  | 0 => none
  | fuel+1 => do
    let v29 := u2i v23
    let v30 ← listGet v0 v29
    find_b5 fuel v0 v1 v9 v10 v23 v30
def find_b5 (fuel : Nat) (v0 : Array Int) (v1 : Int) (v9 : Nat) (v10 : Nat) (v23 : Nat) (v30 : Int) : M Nat :=
  match fuel with
  | 0 => none
  | fuel+1 => do
    let v36 := decide (v30 < v1)
    if v36 then
      find_b6 fuel v0 v1 v10 v23
    else
      find_b1 fuel v0 v1 v9 v23
def find_b6 (fuel : Nat) (v0 : Array Int) (v1 : Int) (v10 : Nat) (v23 : Nat) : M Nat :=
  match fuel with
  | 0 => none
  | fuel+1 => do
    let v37 : Nat := 1
    let v38 ← uaddChk v23 v37
    find_b1 fuel v0 v1 v38 v10
def find_b7 (fuel : Nat) : M Nat :=
  match fuel with
  | 0 => none
  | fuel+1 => do
    some .fault
def find_b8 (fuel : Nat) (v9 : Nat) : M Nat :=
  match fuel with
  | 0 => none
  | fuel+1 => do
    pure v9
end

-- exported 1 functions, skipped 1

#eval repr (find_b0 100 #[1,3,5] 3)
#eval repr (find_b0 100 #[1,3,5] 4)
#eval repr (find_b0 100 #[] 4)
