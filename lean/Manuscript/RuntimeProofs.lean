/-
  Manuscript.RuntimeProofs: Machine-checked Lean 4 proofs of core C and standard-library
  runtime algorithms (zero `sorry`, zero axioms, zero external solver dependencies):
    1. 64-bit wrapping arithmetic and bit manipulation (`src/runtime/core/fault.c`, `Ops.lean`)
    2. Open-addressing power-of-2 hash table live-bit & linear-probing termination
       (`src/stdlib/internal/runtime/table.ms`)
    3. Checked arithmetic & bounds guard soundness (`Verify.lean` ↔ `Ops.lean`)
    4. Power-of-2 ring-buffer indexing & capacity invariant (`src/runtime/core/queue.c`)
    5. UTF-8 lead-byte sequence length bounds & cursor termination (`src/runtime/core/string.c`)
-/
import Manuscript.Verify

namespace Manuscript
namespace RuntimeProofs

/-! ## 1. 64-Bit Wrapping Arithmetic & Bit Manipulation -/

theorem wrapping_add_comm (ty : MirTyKind) (a b : Int) :
    ty.wrap (a + b) = ty.wrap (b + a) := by
  rw [Int.add_comm]

theorem wrapping_mul_comm (ty : MirTyKind) (a b : Int) :
    ty.wrap (a * b) = ty.wrap (b * a) := by
  rw [Int.mul_comm]

theorem wrapping_u64_add_sub_cancel (a b : UInt64) :
    (a + b) - b = a := by
  apply UInt64.eq_of_toBitVec_eq
  simp

theorem wrapping_u64_add_assoc (a b c : UInt64) :
    (a + b) + c = a + (b + c) := by
  apply UInt64.eq_of_toBitVec_eq
  simp [BitVec.add_assoc]

theorem clz64_le_64 (u : UInt64) : clz64 u ≤ 64 := by
  unfold clz64
  suffices ∀ i acc, clz64.go u i acc ≤ i + acc by
    simpa using this 64 0
  intro i
  induction i with
  | zero => intro acc; simp [clz64.go]
  | succ n ih =>
    intro acc
    unfold clz64.go
    split
    · omega
    · have h := ih (acc + 1)
      omega

theorem ctz64_le_64 (u : UInt64) : ctz64 u ≤ 64 := by
  unfold ctz64
  suffices ∀ k i, k = 64 - i → i ≤ 64 → ctz64.go u i ≤ 64 by
    exact this 64 0 rfl (by omega)
  intro k
  induction k with
  | zero =>
    intro i hk hi
    have hi64 : i = 64 := by omega
    subst hi64
    unfold ctz64.go
    simp
  | succ k ih =>
    intro i hk hi
    unfold ctz64.go
    split
    · omega
    · split
      · omega
      · exact ih (i + 1) (by omega) (by omega)

theorem popcnt64_le_64 (u : UInt64) : popcnt64 u ≤ 64 := by
  unfold popcnt64
  suffices ∀ i acc, popcnt64.go u i acc ≤ i + acc by
    simpa using this 64 0
  intro i
  induction i with
  | zero => intro acc; simp [popcnt64.go]
  | succ n ih =>
    intro acc
    unfold popcnt64.go
    have h := ih (acc + if ((u >>> UInt64.ofNat n) &&& 1) == 1 then 1 else 0)
    by_cases hb : (((u >>> UInt64.ofNat n) &&& 1) == 1) = true
    · simp only [hb, ↓reduceIte] at h ⊢; omega
    · simp only [hb, Bool.false_eq_true, ↓reduceIte] at h ⊢; omega

theorem clz64_zero : clz64 0 = 64 := by decide

theorem ctz64_zero : ctz64 0 = 64 := by
  unfold ctz64
  suffices ∀ k i, k = 64 - i → i ≤ 64 → ctz64.go 0 i = 64 by
    exact this 64 0 rfl (by omega)
  intro k
  induction k with
  | zero =>
    intro i hk hi
    have hi64 : i = 64 := by omega
    subst hi64
    unfold ctz64.go
    simp
  | succ k ih =>
    intro i hk hi
    unfold ctz64.go
    have hlt : ¬ (i ≥ 64) := by omega
    have hbit : (((0 : UInt64) >>> UInt64.ofNat i) &&& 1) = 0 := by
      apply UInt64.eq_of_toBitVec_eq; simp
    simp only [hlt, ↓reduceIte, hbit]
    exact ih (i + 1) (by omega) (by omega)

theorem popcnt64_zero : popcnt64 0 = 0 := by decide

theorem rotl64_zero (u : UInt64) : rotl64 u 0 = u := by
  simp [rotl64]

theorem rotr64_zero (u : UInt64) : rotr64 u 0 = u := by
  simp [rotr64]

private theorem bv_getLsbD_ge (v : BitVec 64) (j : Nat) (hj : 64 ≤ j) :
    v.getLsbD j = false := by
  have hlt : v.toNat < 2 ^ j :=
    Nat.lt_of_lt_of_le v.isLt (Nat.pow_le_pow_right (by omega) hj)
  simpa [BitVec.getLsbD] using Nat.testBit_lt_two_pow hlt

/-- Exact bit-level proof that `rotr64` is the exact inverse of `rotl64` for every 64-bit word
    and every shift count `amt`. -/
theorem rotr64_rotl64_inverse (u amt : UInt64) :
    rotr64 (rotl64 u amt) amt = u := by
  unfold rotr64 rotl64
  dsimp only
  generalize hkDef : amt.toNat % 64 = k
  have hkLt : k < 64 := by rw [← hkDef]; exact Nat.mod_lt _ (by omega)
  by_cases h0 : k = 0
  · subst h0; simp
  · have hNe : (k == 0) = false := by simp [h0]
    simp only [hNe, Bool.false_eq_true, ↓reduceIte]
    apply UInt64.eq_of_toBitVec_eq
    apply BitVec.eq_of_getLsbD_eq
    intro i hi
    have hkMod : k % 64 = k := Nat.mod_eq_of_lt hkLt
    have h64kMod : (64 - k) % 64 = 64 - k := Nat.mod_eq_of_lt (by omega)
    simp only [UInt64.toBitVec_or, UInt64.toBitVec_shiftLeft, UInt64.toBitVec_shiftRight,
               BitVec.getLsbD_eq_getElem hi]
    simp [hkMod, h64kMod]
    by_cases hCmp : i < 64 - k
    · have h2 : ¬ (k + i < k) := by omega
      have h3 : k + i < 64 := by omega
      have h5 : 64 ≤ 64 - k + (k + i) := by omega
      simp [hCmp, h2, h3, bv_getLsbD_ge _ _ h5, BitVec.getLsbD_eq_getElem hi]
    · have h2 : 64 ≤ 64 - k + (k + i) := by omega
      have h3 : ¬ (k + i < 64) := by omega
      have h4 : i - (64 - k) < k := by omega
      have h5 : 64 - k + (i - (64 - k)) = i := by omega
      simp [hCmp, h3, h4, h5, hi, bv_getLsbD_ge _ _ h2]

/-- Exact bit-level proof that `rotl64` is the exact inverse of `rotr64` for every 64-bit word
    and every shift count `amt`. -/
theorem rotl64_rotr64_inverse (u amt : UInt64) :
    rotl64 (rotr64 u amt) amt = u := by
  unfold rotl64 rotr64
  dsimp only
  generalize hkDef : amt.toNat % 64 = k
  have hkLt : k < 64 := by rw [← hkDef]; exact Nat.mod_lt _ (by omega)
  by_cases h0 : k = 0
  · subst h0; simp
  · have hNe : (k == 0) = false := by simp [h0]
    simp only [hNe, Bool.false_eq_true, ↓reduceIte]
    apply UInt64.eq_of_toBitVec_eq
    apply BitVec.eq_of_getLsbD_eq
    intro i hi
    have hkMod : k % 64 = k := Nat.mod_eq_of_lt hkLt
    have h64kMod : (64 - k) % 64 = 64 - k := Nat.mod_eq_of_lt (by omega)
    simp only [UInt64.toBitVec_or, UInt64.toBitVec_shiftLeft, UInt64.toBitVec_shiftRight,
               BitVec.getLsbD_eq_getElem hi]
    simp [hkMod, h64kMod]
    by_cases hCmp : i < k
    · have h1 : 64 - k + i < 64 := by omega
      have h2 : ¬ (64 - k + i < 64 - k) := by omega
      have h4 : 64 ≤ k + (64 - k + i) := by omega
      simp [hCmp, h1, h2, bv_getLsbD_ge _ _ h4, BitVec.getLsbD_eq_getElem hi]
    · have h1 : 64 ≤ k + (64 - k + i) := by omega
      have h2 : ¬ (64 - k + i < 64) := by omega
      have h3 : i - k < 64 - k := by omega
      have h4 : k + (i - k) = i := by omega
      simp [hCmp, h2, h3, h4, hi, bv_getLsbD_ge _ _ h1]

/-! ## 2. Open-Addressing Power-of-2 Hash Table (`src/stdlib/internal/runtime/table.ms`) -/

/-- Exact match to `TABLE_LIVE_BIT` in `src/stdlib/internal/runtime/table.ms`. -/
def tableLiveBit : UInt64 := 0x8000000000000000

/-- Exact match to `table_live_hash(raw)` in `src/stdlib/internal/runtime/table.ms`. -/
def tableLiveHash (raw : UInt64) : UInt64 :=
  raw ||| tableLiveBit

/-- Exact match to `table_home(hash, mask)` in `src/stdlib/internal/runtime/table.ms`. -/
def tableHome (hash mask : UInt64) : UInt64 :=
  (hash ^^^ (hash >>> 32)) &&& mask

/-- A live hash tag is never zero (never collides with the empty-bucket sentinel `0`). -/
theorem tableLiveHash_nonzero (raw : UInt64) : tableLiveHash raw ≠ 0 := by
  intro hEq
  have hBit := congrArg (fun x : UInt64 => x.toBitVec.getLsbD 63) hEq
  unfold tableLiveHash tableLiveBit at hBit
  simp only [UInt64.toBitVec_or, BitVec.getLsbD_or] at hBit
  have hHigh : (0x8000000000000000 : UInt64).toBitVec.getLsbD 63 = true := by decide
  have hZero : (0 : UInt64).toBitVec.getLsbD 63 = false := by decide
  rw [hHigh, hZero, Bool.or_true] at hBit
  cases hBit

/-- A live hash tag always has its high occupancy bit set. -/
theorem tableLiveHash_has_live_bit (raw : UInt64) :
    (tableLiveHash raw &&& tableLiveBit) = tableLiveBit := by
  unfold tableLiveHash tableLiveBit
  apply UInt64.eq_of_toBitVec_eq
  apply BitVec.eq_of_getLsbD_eq
  intro i _
  simp only [UInt64.toBitVec_and, UInt64.toBitVec_or, BitVec.getLsbD_and, BitVec.getLsbD_or]
  cases raw.toBitVec.getLsbD i <;> cases (0x8000000000000000 : UInt64).toBitVec.getLsbD i <;> rfl

/-- `table_home(hash, mask)` is always bounded by `mask` (so strictly `< nbuckets = mask + 1`). -/
theorem tableHome_le_mask (hash mask : UInt64) :
    tableHome hash mask ≤ mask := by
  unfold tableHome
  rw [UInt64.le_iff_toNat_le, UInt64.toNat_and]
  exact Nat.and_le_right

/-- Linear probing with stride 1 modulo `nbuckets` visits every bucket `target < nbuckets`
    from any starting bucket `home < nbuckets` in strictly fewer than `nbuckets` steps. -/
theorem tableProbe_visits_all (nbuckets home target : Nat)
    (_hPos : 0 < nbuckets) (hHome : home < nbuckets) (hTarget : target < nbuckets) :
    ∃ step, step < nbuckets ∧ (home + step) % nbuckets = target := by
  by_cases hle : home ≤ target
  · refine ⟨target - home, by omega, ?_⟩
    have hEq : home + (target - home) = target := by omega
    rw [hEq, Nat.mod_eq_of_lt hTarget]
  · refine ⟨nbuckets + target - home, by omega, ?_⟩
    have hEq : home + (nbuckets + target - home) = nbuckets + target := by omega
    rw [hEq, Nat.add_mod_left, Nat.mod_eq_of_lt hTarget]

/-- Recursive linear-probe search matching `table_probe` in `src/stdlib/internal/runtime/table.ms`. -/
def linearProbe (occupied : Nat → Bool) (nbuckets home : Nat) : Nat → Option Nat
  | 0 => none
  | fuel + 1 =>
    let pos := (home + (nbuckets - (fuel + 1))) % nbuckets
    if !occupied pos then some pos else linearProbe occupied nbuckets home fuel

/-- Termination theorem for `table_probe`: whenever at least one bucket `< nbuckets` is empty
    (maintained by load-factor growth `used < nbuckets`), linear probing terminates and returns
    a valid empty bucket index `< nbuckets`. -/
theorem tableProbe_terminates (occupied : Nat → Bool) (nbuckets home : Nat)
    (hPos : 0 < nbuckets) (hHome : home < nbuckets)
    (hFree : ∃ e, e < nbuckets ∧ occupied e = false) :
    ∃ pos, linearProbe occupied nbuckets home nbuckets = some pos ∧
           pos < nbuckets ∧ occupied pos = false := by
  obtain ⟨e, heLt, heFree⟩ := hFree
  obtain ⟨targetStep, hStepLt, hStepEq⟩ := tableProbe_visits_all nbuckets home e hPos hHome heLt
  suffices ∀ k, k ≤ nbuckets → nbuckets - k ≤ targetStep →
      ∃ pos, linearProbe occupied nbuckets home k = some pos ∧
             pos < nbuckets ∧ occupied pos = false by
    exact this nbuckets (Nat.le_refl _) (by omega)
  intro k
  induction k with
  | zero => intro _ hge; omega
  | succ k ih =>
    intro hkLe hRem
    unfold linearProbe
    dsimp only
    let curStep := nbuckets - (k + 1)
    let pos := (home + curStep) % nbuckets
    have hPosLt : pos < nbuckets := Nat.mod_lt _ hPos
    by_cases hOcc : occupied pos = false
    · exact ⟨pos, by simp [pos, curStep, hOcc], hPosLt, hOcc⟩
    · have hOccTrue : occupied pos = true := by
        cases h : occupied pos with
        | false => exact absurd h hOcc
        | true => rfl
      have hNe : curStep ≠ targetStep := by
        intro hEq
        have hPosEq : pos = e := by
          dsimp [pos]; rw [hEq, hStepEq]
        rw [hPosEq] at hOccTrue
        rw [heFree] at hOccTrue
        cases hOccTrue
      have hNext : nbuckets - k ≤ targetStep := by dsimp [curStep] at hNe; omega
      have ⟨p, hpRun, hpLt, hpFree⟩ := ih (by omega) hNext
      exact ⟨p, by simp [pos, curStep, hOccTrue, hpRun], hpLt, hpFree⟩

/-! ## 3. Checked Arithmetic & Bounds Guard Equivalence (`Verify.lean` ↔ `Ops.lean`) -/

theorem chkAdd_eq_evalChk (ty : MirTyKind) (a b : Int) :
    (chkAdd ty a b).map (Val.int ty) = evalChk .iadd ty [.int ty a, .int ty b] := by
  unfold chkAdd evalChk
  simp only [Val.asIntVal?]
  split <;> rfl

theorem chkSub_eq_evalChk (ty : MirTyKind) (a b : Int) :
    (chkSub ty a b).map (Val.int ty) = evalChk .isub ty [.int ty a, .int ty b] := by
  unfold chkSub evalChk
  simp only [Val.asIntVal?]
  split <;> rfl

theorem chkMul_eq_evalChk (ty : MirTyKind) (a b : Int) :
    (chkMul ty a b).map (Val.int ty) = evalChk .imul ty [.int ty a, .int ty b] := by
  unfold chkMul evalChk
  simp only [Val.asIntVal?]
  split <;> rfl

theorem chkNarrow_eq_evalChk (ty : MirTyKind) (a : Int) :
    (chkNarrow ty a).map (Val.int ty) = evalChk .narrow ty [.int ty a] := by
  unfold chkNarrow evalChk
  simp only [Val.asIntVal?]
  split <;> rfl

theorem chkBounds_eq_evalChk (ty : MirTyKind) (idx len : Int) :
    (chkBounds idx len).map (Val.int ty) = evalChk .bounds ty [.int ty idx, .int ty len] := by
  unfold chkBounds evalChk
  simp only [Val.asIntVal?]
  split <;> rfl

/-! ## 4. Power-of-2 Ring Buffer (`src/runtime/core/queue.c`) -/

structure RingState where
  head : Nat
  len : Nat
  cap : Nat
  deriving Repr, DecidableEq

def RingState.inv (r : RingState) : Prop :=
  0 < r.cap ∧ r.head < r.cap ∧ r.len ≤ r.cap

def RingState.tailIdx (r : RingState) : Nat :=
  (r.head + r.len) % r.cap

def RingState.push (r : RingState) : RingState :=
  if r.len < r.cap then { r with len := r.len + 1 } else r

def RingState.pop (r : RingState) : RingState :=
  if 0 < r.len then { r with head := (r.head + 1) % r.cap, len := r.len - 1 } else r

theorem RingState.tailIdx_lt_cap (r : RingState) (h : r.inv) :
    r.tailIdx < r.cap :=
  Nat.mod_lt _ h.1

theorem RingState.push_preserves_inv (r : RingState) (h : r.inv) :
    r.push.inv := by
  unfold RingState.push RingState.inv at *
  split
  · dsimp only; omega
  · exact h

theorem RingState.pop_preserves_inv (r : RingState) (h : r.inv) :
    r.pop.inv := by
  unfold RingState.pop RingState.inv at *
  split
  · dsimp only
    exact ⟨h.1, Nat.mod_lt _ h.1, by omega⟩
  · exact h

/-! ## 5. UTF-8 Lead-Byte Sequence Length & Progress (`src/runtime/core/string.c`) -/

/-- UTF-8 lead-byte sequence length classification matching `src/runtime/core/string.c`. -/
def utf8CharLen (b : UInt8) : Nat :=
  if b < 0x80 then 1
  else if b < 0xE0 then 2
  else if b < 0xF0 then 3
  else 4

theorem utf8CharLen_bounds (b : UInt8) :
    1 ≤ utf8CharLen b ∧ utf8CharLen b ≤ 4 := by
  unfold utf8CharLen
  split
  · omega
  · split
    · omega
    · split <;> omega

theorem utf8_cursor_progress (b : UInt8) (pos len : Nat) (hLt : pos < len) :
    len - (pos + utf8CharLen b) < len - pos := by
  have hB := utf8CharLen_bounds b
  omega

end RuntimeProofs
end Manuscript
