/-
  Manuscript.Verify: Verification predicates, specification combinators, reporting types,
  and automated proof tactics (`ms_prove`, `ms_mir_simp`) for Manuscript Lean verification.
-/
import Manuscript.Loop
import Manuscript.Collections

namespace Manuscript

/-- Verification outcome category for reporting (matches Proven / Assumed / Failed / Unverified). -/
inductive VerifyStatus where
  | proven
  | assumed
  | failed
  | unverified
  deriving Repr, DecidableEq, Inhabited

/-- Verification report entry for one declaration or `verify` block. -/
structure VerifyEntry where
  name : String
  kind : String -- "verify", "invariant", "transition", "constructor", "fault_free"
  file : String
  line : Nat
  status : VerifyStatus
  detail : String := ""
  deriving Repr, DecidableEq, Inhabited

/-! ## Core Verification Predicates -/

/-- A MIR function is fault-free for all inputs satisfying `Pre`. -/
def FaultFree (mod : MirModule) (fid : Nat) (Pre : List Val → Prop) : Prop :=
  ∀ args mem, Pre args → CallFaultFree mod fid args mem

/-- A MIR function satisfies a full Hoare specification `(Pre, Post)` with no faults. -/
def SatisfiesSpec (mod : MirModule) (fid : Nat)
    (Pre : List Val → Prop) (Post : List Val → Val → Prop) : Prop :=
  ∀ args mem, Pre args →
    ∃ fuel val mem' trust,
      evalFunc mod fuel fid args mem = .ret val mem' trust ∧ Post args val

/-- A type invariant `inv` is preserved by a mutating method `fn var T.m(self, args...)`. -/
def InvariantPreserved {T Args R : Type}
    (inv : T → Prop)
    (pre : T → Args → Prop)
    (method : T → Args → Except String (T × R)) : Prop :=
  ∀ self args, inv self → pre self args →
    ∃ self' res, method self args = .ok (self', res) ∧ inv self'

/-- A state-machine transition law `trans preState postState` holds across `fn var T.m`. -/
def TransitionPreserved {T Args R : Type}
    (inv : T → Prop)
    (trans : T → T → Prop)
    (pre : T → Args → Prop)
    (method : T → Args → Except String (T × R)) : Prop :=
  ∀ self args, inv self → pre self args →
    ∃ self' res, method self args = .ok (self', res) ∧ inv self' ∧ trans self self'

/-- A constructor function always produces values satisfying `inv`. -/
def ConstructorValid {Args T : Type}
    (inv : T → Prop)
    (pre : Args → Prop)
    (ctor : Args → Except String T) : Prop :=
  ∀ args, pre args →
    ∃ v, ctor args = .ok v ∧ inv v

/-- A `verify "name" { ... }` block specification: for all symbolic inputs satisfying `require`,
    no fault occurs and `prove` holds. -/
def VerifyBlockValid {Inputs : Type}
    (req : Inputs → Prop)
    (prop : Inputs → Prop) : Prop :=
  ∀ x, req x → prop x

/-- Checked arithmetic helpers for shallowly embedded Manuscript specifications & MIR proofs. -/
def chkAdd (ty : MirTyKind) (a b : Int) : Except String Int :=
  if ty.inRangeBool (a + b) then .ok (a + b) else .error "integer overflow (iadd)"

def chkSub (ty : MirTyKind) (a b : Int) : Except String Int :=
  if ty.inRangeBool (a - b) then .ok (a - b) else .error "integer overflow (isub)"

def chkMul (ty : MirTyKind) (a b : Int) : Except String Int :=
  if ty.inRangeBool (a * b) then .ok (a * b) else .error "integer overflow (imul)"

def chkDiv (ty : MirTyKind) (a b : Int) : Except String Int :=
  if b == 0 then .error "division by zero"
  else if ty.isSignedInt && a == ty.intMin && b == -1 then .error "division overflow"
  else .ok (truncDiv a b)

def chkRem (ty : MirTyKind) (a b : Int) : Except String Int :=
  if b == 0 then .error "remainder by zero"
  else if ty.isSignedInt && b == -1 then .ok 0
  else .ok (truncRem a b)

def chkNarrow (ty : MirTyKind) (a : Int) : Except String Int :=
  if ty.inRangeBool a then .ok a else .error "integer range overflow (narrow)"

def chkBounds (idx len : Int) : Except String Int :=
  if 0 ≤ idx ∧ idx < len then .ok idx else .error "index out of range (bounds)"

/-! ## Simplification Lemmas for Automatic Proof Discharge -/

@[simp] theorem chkAdd_ok {ty : MirTyKind} {a b : Int}
    (h : ty.intMin ≤ a + b ∧ a + b ≤ ty.intMax) :
    chkAdd ty a b = .ok (a + b) := by
  simp [chkAdd, MirTyKind.inRangeBool, h]

@[simp] theorem chkSub_ok {ty : MirTyKind} {a b : Int}
    (h : ty.intMin ≤ a - b ∧ a - b ≤ ty.intMax) :
    chkSub ty a b = .ok (a - b) := by
  simp [chkSub, MirTyKind.inRangeBool, h]

@[simp] theorem chkMul_ok {ty : MirTyKind} {a b : Int}
    (h : ty.intMin ≤ a * b ∧ a * b ≤ ty.intMax) :
    chkMul ty a b = .ok (a * b) := by
  simp [chkMul, MirTyKind.inRangeBool, h]

@[simp] theorem chkBounds_ok {idx len : Int} (h0 : 0 ≤ idx) (h1 : idx < len) :
    chkBounds idx len = .ok idx := by
  simp [chkBounds, h0, h1]

@[simp] theorem evalChk_iadd_ok {ty : MirTyKind} {a b : Int}
    (h : ty.intMin ≤ a + b ∧ a + b ≤ ty.intMax) :
    evalChk .iadd ty [.int ty a, .int ty b] = .ok (.int ty (a + b)) := by
  simp [evalChk, Val.asIntVal?, MirTyKind.inRangeBool, h]

@[simp] theorem evalChk_isub_ok {ty : MirTyKind} {a b : Int}
    (h : ty.intMin ≤ a - b ∧ a - b ≤ ty.intMax) :
    evalChk .isub ty [.int ty a, .int ty b] = .ok (.int ty (a - b)) := by
  simp [evalChk, Val.asIntVal?, MirTyKind.inRangeBool, h]

@[simp] theorem evalChk_uadd_ok {ty : MirTyKind} {a b : Int}
    (h : ty.intMin ≤ a + b ∧ a + b ≤ ty.intMax) :
    evalChk .uadd ty [.int ty a, .int ty b] = .ok (.int ty (a + b)) := by
  simp [evalChk, Val.asIntVal?, MirTyKind.inRangeBool, h]

@[simp] theorem evalChk_usub_ok {ty : MirTyKind} {a b : Int}
    (h : ty.intMin ≤ a - b ∧ a - b ≤ ty.intMax) :
    evalChk .usub ty [.int ty a, .int ty b] = .ok (.int ty (a - b)) := by
  simp [evalChk, Val.asIntVal?, MirTyKind.inRangeBool, h]

@[simp] theorem evalChk_bounds_ok {ty : MirTyKind} {i n : Int}
    (h0 : 0 ≤ i) (h1 : i < n) :
    evalChk .bounds ty [.int ty i, .int ty n] = .ok (.int ty i) := by
  simp [evalChk, Val.asIntVal?, h0, h1]

/-- Convexity helper: for `0 ≤ i ≤ n`, `a + i * d` stays between `a` and `a + n * d`. -/
private theorem linear_in_range (a d i n lo hi : Int)
    (hi0 : 0 ≤ i) (hin : i ≤ n)
    (ha : lo ≤ a ∧ a ≤ hi)
    (he : lo ≤ a + n * d ∧ a + n * d ≤ hi) :
    lo ≤ a + i * d ∧ a + i * d ≤ hi := by
  by_cases hd : 0 ≤ d
  · have h1 : 0 ≤ i * d := Int.mul_nonneg hi0 hd
    have h2 : i * d ≤ n * d := Int.mul_le_mul_of_nonneg_right hin hd
    omega
  · have hd' : 0 ≤ -d := by omega
    have h1 : 0 ≤ i * (-d) := Int.mul_nonneg hi0 hd'
    have h2 : i * (-d) ≤ n * (-d) := Int.mul_le_mul_of_nonneg_right hin hd'
    have eq1 : i * (-d) = -(i * d) := Int.mul_neg i d
    have eq2 : n * (-d) = -(n * d) := Int.mul_neg n d
    omega

/-- Closed-form induction lemma for counted ascending loops (`for i in 0..n` / `while i < n`)
    with an affine checked accumulator (`acc = acc + delta`), proving both fault-freedom and
    exact final result `(n, acc0 + n * delta)` for arbitrary symbolic `n ≥ 0`. -/
theorem runLoop_counted_up_linear (n acc0 delta : Int)
    (hn0 : 0 ≤ n) (hnMax : n ≤ MirTyKind.intMax .int)
    (hStart : MirTyKind.inRange .int acc0)
    (hEnd : MirTyKind.inRange .int (acc0 + n * delta))
    (fuel : Nat) (hFuel : n.toNat < fuel) :
    runLoop (fun p : Int × Int => decide (p.1 < n))
            (fun p : Int × Int =>
              Except.bind (chkAdd .int p.2 delta) fun acc' =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', acc'))
            fuel (0, acc0) = .ok (n, acc0 + n * delta) := by
  let Inv : Int × Int → Prop := fun p => 0 ≤ p.1 ∧ p.1 ≤ n ∧ p.2 = acc0 + p.1 * delta
  let meas : Int × Int → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 < n) = true →
      ∃ s', (Except.bind (chkAdd .int s.2 delta) fun acc' =>
             Except.bind (chkAdd .int s.1 1) fun i' =>
             Except.ok (i', acc')) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨hi0, hin, hacc⟩ hCond
    dsimp only at hi0 hin hacc hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hAccRange : MirTyKind.inRange .int (acc + delta) := by
      have hNext : acc + delta = acc0 + (i + 1) * delta := by
        rw [hacc, Int.add_mul, Int.one_mul]; omega
      rw [hNext]
      exact linear_in_range acc0 delta (i + 1) n _ _ (by omega) (by omega) hStart hEnd
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢
      omega
    refine ⟨(i + 1, acc + delta), ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
    · simp only [chkAdd_ok hAccRange, chkAdd_ok hIRange, Except.bind]
    · dsimp only; rw [hacc, Int.add_mul, Int.one_mul]; omega
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, accFin⟩, hRun, ⟨_, hinFin, hAccFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (0, acc0) ⟨Int.le_refl 0, hn0, by simp⟩ (by dsimp [meas]; omega)
  dsimp only at hinFin hAccFin hNotCond
  have hEq : iFin = n := by
    have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
    omega
  subst hEq
  rw [hRun, hAccFin]

/-- Closed-form induction lemma for counted ascending loops with subtracting checked accumulator
    (`for i in 0..n { acc = acc - delta }`). -/
theorem runLoop_counted_up_linear_sub (n acc0 delta : Int)
    (hn0 : 0 ≤ n) (hnMax : n ≤ MirTyKind.intMax .int)
    (hStart : MirTyKind.inRange .int acc0)
    (hEnd : MirTyKind.inRange .int (acc0 - n * delta))
    (fuel : Nat) (hFuel : n.toNat < fuel) :
    runLoop (fun p : Int × Int => decide (p.1 < n))
            (fun p : Int × Int =>
              Except.bind (chkSub .int p.2 delta) fun acc' =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', acc'))
            fuel (0, acc0) = .ok (n, acc0 - n * delta) := by
  let Inv : Int × Int → Prop := fun p => 0 ≤ p.1 ∧ p.1 ≤ n ∧ p.2 = acc0 - p.1 * delta
  let meas : Int × Int → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 < n) = true →
      ∃ s', (Except.bind (chkSub .int s.2 delta) fun acc' =>
             Except.bind (chkAdd .int s.1 1) fun i' =>
             Except.ok (i', acc')) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨hi0, hin, hacc⟩ hCond
    dsimp only at hi0 hin hacc hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hAccRange : MirTyKind.inRange .int (acc - delta) := by
      have hNext : acc - delta = acc0 + (i + 1) * (-delta) := by
        rw [hacc, Int.mul_neg, Int.add_mul, Int.one_mul]; omega
      rw [hNext]
      have hEnd' : MirTyKind.inRange .int (acc0 + n * (-delta)) := by
        rw [Int.mul_neg]; exact hEnd
      exact linear_in_range acc0 (-delta) (i + 1) n _ _ (by omega) (by omega) hStart hEnd'
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢
      omega
    refine ⟨(i + 1, acc - delta), ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
    · simp only [chkSub_ok hAccRange, chkAdd_ok hIRange, Except.bind]
    · dsimp only; rw [hacc, Int.add_mul, Int.one_mul]; omega
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, accFin⟩, hRun, ⟨_, hinFin, hAccFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (0, acc0) ⟨Int.le_refl 0, hn0, by simp⟩ (by dsimp [meas]; omega)
  dsimp only at hinFin hAccFin hNotCond
  have hEq : iFin = n := by
    have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
    omega
  subst hEq
  rw [hRun, hAccFin]

/-- Closed-form induction lemma for counted descending loops (`while i > 0 { acc = acc + delta; i = i - 1 }`). -/
theorem runLoop_counted_down_linear (start acc0 delta : Int)
    (hs0 : 0 ≤ start) (hsMax : start ≤ MirTyKind.intMax .int)
    (hStart : MirTyKind.inRange .int acc0)
    (hEnd : MirTyKind.inRange .int (acc0 + start * delta))
    (fuel : Nat) (hFuel : start.toNat < fuel) :
    runLoop (fun p : Int × Int => decide (p.1 > 0))
            (fun p : Int × Int =>
              Except.bind (chkAdd .int p.2 delta) fun acc' =>
              Except.bind (chkSub .int p.1 1) fun i' =>
              Except.ok (i', acc'))
            fuel (start, acc0) = .ok (0, acc0 + start * delta) := by
  let Inv : Int × Int → Prop := fun p => 0 ≤ p.1 ∧ p.1 ≤ start ∧ p.2 = acc0 + (start - p.1) * delta
  let meas : Int × Int → Nat := fun p => p.1.toNat
  have hStep : ∀ s, Inv s → decide (s.1 > 0) = true →
      ∃ s', (Except.bind (chkAdd .int s.2 delta) fun acc' =>
             Except.bind (chkSub .int s.1 1) fun i' =>
             Except.ok (i', acc')) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨hi0, his, hacc⟩ hCond
    dsimp only at hi0 his hacc hCond
    have hgt : i > 0 := of_decide_eq_true hCond
    have hAccRange : MirTyKind.inRange .int (acc + delta) := by
      have hNext : acc + delta = acc0 + (start - (i - 1)) * delta := by
        have hSub : start - (i - 1) = (start - i) + 1 := by omega
        rw [hacc, hSub, Int.add_mul, Int.one_mul]; omega
      rw [hNext]
      exact linear_in_range acc0 delta (start - (i - 1)) start _ _ (by omega) (by omega) hStart hEnd
    have hIRange : MirTyKind.inRange .int (i - 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hsMax ⊢
      omega
    refine ⟨(i - 1, acc + delta), ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
    · simp only [chkAdd_ok hAccRange, chkSub_ok hIRange, Except.bind]
    · dsimp only
      have hSub : start - (i - 1) = (start - i) + 1 := by omega
      rw [hacc, hSub, Int.add_mul, Int.one_mul]; omega
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, accFin⟩, hRun, ⟨hi0, _, hAccFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (start, acc0) ⟨hs0, Int.le_refl _, by simp⟩ (by dsimp [meas]; omega)
  dsimp only at hi0 hAccFin hNotCond
  have hEq : iFin = 0 := by
    have hle : ¬ (iFin > 0) := of_decide_eq_false hNotCond
    omega
  subst hEq
  simp only [Int.sub_zero] at hAccFin
  rw [hRun, hAccFin]

/-- Closed-form induction lemma for triangular summation loops (`for i in 0..n { total = total + i }`),
    proving exact closed form `acc0 + n * (n - 1) / 2` for all symbolic `n ≥ 0`. -/
theorem runLoop_counted_up_triangular (n acc0 : Int)
    (hn0 : 0 ≤ n) (hnMax : n ≤ MirTyKind.intMax .int)
    (hStart : MirTyKind.inRange .int acc0)
    (hEnd : MirTyKind.inRange .int (acc0 + n * (n - 1) / 2))
    (fuel : Nat) (hFuel : n.toNat < fuel) :
    runLoop (fun p : Int × Int => decide (p.1 < n))
            (fun p : Int × Int =>
              Except.bind (chkAdd .int p.2 p.1) fun acc' =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', acc'))
            fuel (0, acc0) = .ok (n, acc0 + n * (n - 1) / 2) := by
  have tri_step : ∀ i : Int, 0 ≤ i → i * (i - 1) / 2 + i = (i + 1) * i / 2 := by
    intro i _
    have h2 : i * (i - 1) + 2 * i = (i + 1) * i := by
      rw [Int.mul_sub, Int.add_mul, Int.one_mul, Int.mul_one]; omega
    have hEven : (i * (i - 1)) % 2 = 0 := by
      have hmod : i % 2 = 0 ∨ i % 2 = 1 := by omega
      rcases hmod with h0 | h1
      · rw [Int.mul_emod, h0]; simp
      · have h1' : (i - 1) % 2 = 0 := by omega
        rw [Int.mul_emod, h1']; simp
    omega
  have tri_mono : ∀ a b : Int, 0 ≤ a → a ≤ b → a * (a - 1) / 2 ≤ b * (b - 1) / 2 := by
    intro a b ha hab
    have hdiff : b * (b - 1) - a * (a - 1) = (b - a) * (b + a - 1) := by
      have h1 : b * (b - 1) = b * b - b := by rw [Int.mul_sub, Int.mul_one]
      have h2 : a * (a - 1) = a * a - a := by rw [Int.mul_sub, Int.mul_one]
      have h3 : (b - a) * (b + a - 1) = b * b - a * a - (b - a) := by
        rw [Int.sub_mul, Int.mul_sub, Int.mul_sub, Int.mul_add, Int.mul_add, Int.mul_one, Int.mul_one,
            Int.mul_comm a b]
        omega
      omega
    have hnn : 0 ≤ (b - a) * (b + a - 1) := by
      by_cases hba : b = a
      · subst hba; simp
      · exact Int.mul_nonneg (by omega) (by omega)
    omega
  let Inv : Int × Int → Prop := fun p => 0 ≤ p.1 ∧ p.1 ≤ n ∧ p.2 = acc0 + p.1 * (p.1 - 1) / 2
  let meas : Int × Int → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 < n) = true →
      ∃ s', (Except.bind (chkAdd .int s.2 s.1) fun acc' =>
             Except.bind (chkAdd .int s.1 1) fun i' =>
             Except.ok (i', acc')) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨hi0, hin, hacc⟩ hCond
    dsimp only at hi0 hin hacc hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hNextEq : acc + i = acc0 + (i + 1) * i / 2 := by
      have hs := tri_step i hi0
      omega
    have hAccRange : MirTyKind.inRange .int (acc + i) := by
      rw [hNextEq]
      have hLo : (0 : Int) ≤ (i + 1) * i / 2 := by
        have h0 := tri_mono 0 (i + 1) (Int.le_refl 0) (by omega)
        simp at h0; exact h0
      have hHi : (i + 1) * i / 2 ≤ n * (n - 1) / 2 := by
        have hm := tri_mono (i + 1) n (by omega) (by omega)
        simpa using hm
      simp only [MirTyKind.inRange] at hStart hEnd ⊢
      omega
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢
      omega
    refine ⟨(i + 1, acc + i), ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
    · simp only [chkAdd_ok hAccRange, chkAdd_ok hIRange, Except.bind]
    · dsimp only; simpa using hNextEq
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, accFin⟩, hRun, ⟨_, _, hAccFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (0, acc0) ⟨Int.le_refl 0, hn0, by simp⟩ (by dsimp [meas]; omega)
  dsimp only at hAccFin hNotCond
  have hEq : iFin = n := by
    have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
    omega
  subst hEq
  rw [hRun, hAccFin]

/-- Non-linear range bound for triangular sums: `0 ≤ n ≤ 3_000_000_000` and bounded `acc0`
    implies `acc0 + n * (n - 1) / 2` stays in signed 64-bit `Int` range. -/
theorem triangular_in_range (n acc0 : Int)
    (hn0 : 0 ≤ n) (hnHi : n ≤ 3000000000)
    (ha0 : -4000000000000000000 ≤ acc0) (ha1 : acc0 ≤ 4000000000000000000) :
    MirTyKind.inRange .int (acc0 + n * (n - 1) / 2) := by
  have hlo : (0 : Int) ≤ n * (n - 1) := by
    by_cases hz : n = 0
    · subst hz; simp
    · exact Int.mul_nonneg hn0 (by omega)
  have hhi : n * (n - 1) ≤ 3000000000 * 3000000000 := by
    by_cases hz : n = 0
    · subst hz; decide
    · have h1 : n * (n - 1) ≤ n * 3000000000 := Int.mul_le_mul_of_nonneg_left (by omega) hn0
      have h2 : n * 3000000000 ≤ 3000000000 * 3000000000 := Int.mul_le_mul_of_nonneg_right hnHi (by omega)
      omega
  simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax]
  omega

/-- Closed-form induction for `for x in xs { acc = acc + delta }` where the MIR loop body checks
    `chkBounds p.1 (Int.ofNat xs.length)` on each iteration. Proves both bounds-check safety and
    exact final result `(Int.ofNat xs.length, acc0 + Int.ofNat xs.length * delta)`. -/
theorem runLoop_list_count_add {α : Type} (xs : List α) (acc0 delta : Int)
    (hnMax : (xs.length : Int) ≤ MirTyKind.intMax .int)
    (hStart : MirTyKind.inRange .int acc0)
    (hEnd : MirTyKind.inRange .int (acc0 + (xs.length : Int) * delta))
    (fuel : Nat) (hFuel : xs.length < fuel) :
    runLoop (fun p : Int × Int => decide (p.1 < (xs.length : Int)))
            (fun p : Int × Int =>
              Except.bind (chkBounds p.1 (xs.length : Int)) fun _ =>
              Except.bind (chkAdd .int p.2 delta) fun acc' =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', acc'))
            fuel (0, acc0) = .ok ((xs.length : Int), acc0 + (xs.length : Int) * delta) := by
  let n : Int := (xs.length : Int)
  let Inv : Int × Int → Prop := fun p => 0 ≤ p.1 ∧ p.1 ≤ n ∧ p.2 = acc0 + p.1 * delta
  let meas : Int × Int → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 < n) = true →
      ∃ s', (Except.bind (chkBounds s.1 n) fun _ =>
             Except.bind (chkAdd .int s.2 delta) fun acc' =>
             Except.bind (chkAdd .int s.1 1) fun i' =>
             Except.ok (i', acc')) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨hi0, hin, hacc⟩ hCond
    dsimp only at hi0 hin hacc hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hBnd : chkBounds i n = .ok i := by
      simp only [chkBounds, hi0, hlt, and_self, ↓reduceIte]
    have hAccRange : MirTyKind.inRange .int (acc + delta) := by
      have hNext : acc + delta = acc0 + (i + 1) * delta := by
        rw [hacc, Int.add_mul, Int.one_mul]; omega
      rw [hNext]
      exact linear_in_range acc0 delta (i + 1) n _ _ (by omega) (by omega) hStart hEnd
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢; omega
    refine ⟨(i + 1, acc + delta), ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
    · simp only [hBnd, chkAdd_ok hAccRange, chkAdd_ok hIRange, Except.bind]
    · dsimp only; rw [hacc, Int.add_mul, Int.one_mul]; omega
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, accFin⟩, hRun, ⟨_, hinFin, hAccFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (0, acc0) ⟨Int.le_refl 0, Int.natCast_nonneg _, by simp⟩ (by dsimp [meas, n]; omega)
  dsimp only at hinFin hAccFin hNotCond
  have hEq : iFin = n := by
    have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
    omega
  subst hEq
  rw [hRun, hAccFin]

/-- Closed-form induction for `for i in 0..xs.length()` that accesses `xs[i]` via `chkBounds`
    and accumulates `acc = acc + xs[i]` (where elements satisfy `lo ≤ x ≤ hi`). -/
theorem runLoop_list_sum_bounded (xs : List Int) (acc0 lo hi : Int)
    (hnMax : (xs.length : Int) ≤ MirTyKind.intMax .int)
    (hElem : ∀ x ∈ xs, lo ≤ x ∧ x ≤ hi)
    (hLo : MirTyKind.intMin .int ≤ acc0 + (xs.length : Int) * lo)
    (hHi : acc0 + (xs.length : Int) * hi ≤ MirTyKind.intMax .int)
    (hLoLe : lo ≤ 0) (hHiGe : 0 ≤ hi)
    (fuel : Nat) (hFuel : xs.length < fuel) :
    runLoop (fun p : Int × Int => decide (p.1 < (xs.length : Int)))
            (fun p : Int × Int =>
              Except.bind (chkBounds p.1 (xs.length : Int)) fun idx =>
              Except.bind (chkAdd .int p.2 (xs.getD idx.toNat 0)) fun acc' =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', acc'))
            fuel (0, acc0) = .ok ((xs.length : Int), xs.foldl (· + ·) acc0) := by
  let n : Int := (xs.length : Int)
  let Inv : Int × Int → Prop := fun p =>
    0 ≤ p.1 ∧ p.1 ≤ n ∧
    p.2 = (xs.take p.1.toNat).foldl (· + ·) acc0 ∧
    acc0 + p.1 * lo ≤ p.2 ∧ p.2 ≤ acc0 + p.1 * hi
  let meas : Int × Int → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 < n) = true →
      ∃ s', (Except.bind (chkBounds s.1 n) fun idx =>
             Except.bind (chkAdd .int s.2 (xs.getD idx.toNat 0)) fun acc' =>
             Except.bind (chkAdd .int s.1 1) fun i' =>
             Except.ok (i', acc')) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨hi0, hin, hfold, haccLo, haccHi⟩ hCond
    dsimp only at hi0 hin hfold haccLo haccHi hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hiNat : i.toNat < xs.length := by dsimp [n] at hlt; omega
    have hMem : xs[i.toNat]'hiNat ∈ xs := List.getElem_mem hiNat
    have hBndElem := hElem _ hMem
    have hGetD : xs.getD i.toNat 0 = xs[i.toNat]'hiNat := by
      simp [List.getD_eq_getElem?_getD, hiNat]
    have hBnd : chkBounds i n = .ok i := by
      simp only [chkBounds, hi0, hlt, and_self, ↓reduceIte]
    have hMulLo : n * lo ≤ (i + 1) * lo := by
      have h1 : (i + 1) * (-lo) ≤ n * (-lo) := Int.mul_le_mul_of_nonneg_right (by omega) (by omega)
      rw [Int.mul_neg, Int.mul_neg] at h1; omega
    have hMulHi : (i + 1) * hi ≤ n * hi := Int.mul_le_mul_of_nonneg_right (by omega) hHiGe
    have hNextLo : acc0 + (i + 1) * lo ≤ acc + xs.getD i.toNat 0 := by
      rw [hGetD, Int.add_mul, Int.one_mul]; omega
    have hNextHi : acc + xs.getD i.toNat 0 ≤ acc0 + (i + 1) * hi := by
      rw [hGetD, Int.add_mul, Int.one_mul]; omega
    have hAccRange : MirTyKind.inRange .int (acc + xs.getD i.toNat 0) := by
      simp only [MirTyKind.inRange, n] at hLo hHi hMulLo hMulHi ⊢
      omega
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢; omega
    have hTake : xs.take (i + 1).toNat = xs.take i.toNat ++ [xs[i.toNat]'hiNat] := by
      have hEqNat : (i + 1).toNat = i.toNat + 1 := by omega
      rw [hEqNat, List.take_succ_eq_append_getElem hiNat]
    refine ⟨(i + 1, acc + xs.getD i.toNat 0), ?_, ⟨by omega, by omega, ?_, hNextLo, hNextHi⟩, ?_⟩
    · simp only [hBnd, chkAdd_ok hAccRange, chkAdd_ok hIRange, Except.bind]
    · dsimp only
      rw [hTake, List.foldl_append, List.foldl_cons, List.foldl_nil, ← hfold, hGetD]
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, accFin⟩, hRun, ⟨_, hinFin, hfoldFin, _, _⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (0, acc0)
      ⟨Int.le_refl 0, Int.natCast_nonneg _, by simp, by simp, by simp⟩
      (by dsimp [meas, n]; omega)
  dsimp only at hinFin hfoldFin hNotCond
  have hEq : iFin = n := by
    have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
    omega
  subst hEq
  have hTakeAll : xs.take n.toNat = xs := by
    have hLen : n.toNat = xs.length := by dsimp [n]
    simp [hLen]
  rw [hRun, hfoldFin, hTakeAll]

/-- Rewrite `(ty.inRangeBool x = true)` directly to a `Prop` conjunction so rewriting `intMin`/`intMax`
    never leaves stale `Decidable` instances inside `decide (...)`. -/
theorem inRangeBool_eq_true (ty : MirTyKind) (x : Int) :
    (ty.inRangeBool x = true) ↔ (ty.intMin ≤ x ∧ x ≤ ty.intMax) := by
  simp [MirTyKind.inRangeBool]

/-- Distribute `Except.bind` over `if-then-else` so checked-op unfolding produces flat `if` trees
    rather than `match` hypotheses that trigger kernel WHNF on 64-bit integer bounds. -/
theorem except_bind_ite {ε α β : Type} (c : Prop) [Decidable c]
    (t e : Except ε α) (f : α → Except ε β) :
    Except.bind (if c then t else e) f = if c then Except.bind t f else Except.bind e f := by
  split <;> rfl

/-- Non-negative `n` implies `0 ≤ n * (n - 1)`. -/
theorem mul_sub_one_nonneg {n : Int} (hn : 0 ≤ n) : 0 ≤ n * (n - 1) := by
  by_cases hz : n = 0
  · subst hz; simp
  · exact Int.mul_nonneg hn (by omega)

/-- For non-negative dividend `a`, truncating division coincides with Euclidean division (`a / b`). -/
theorem truncDiv_eq_ediv_of_nonneg {a b : Int} (ha : 0 ≤ a) :
    truncDiv a b = a / b := by
  unfold truncDiv
  exact Int.tdiv_eq_ediv_of_nonneg ha

theorem truncDiv_nonneg {a b : Int} (ha : 0 ≤ a) (hb : 0 < b) :
    0 ≤ truncDiv a b := by
  rw [truncDiv_eq_ediv_of_nonneg ha]
  exact Int.ediv_nonneg ha (by omega)

theorem truncDiv_le_self {a b : Int} (ha : 0 ≤ a) (hb : 0 < b) :
    truncDiv a b ≤ a := by
  rw [truncDiv_eq_ediv_of_nonneg ha]
  have h1 : a / b * b ≤ a := Int.ediv_mul_le a (by omega)
  have h2 : a / b * 1 ≤ a / b * b :=
    Int.mul_le_mul_of_nonneg_left (by omega) (Int.ediv_nonneg ha (by omega))
  omega

theorem truncRem_eq_emod_of_nonneg {a b : Int} (ha : 0 ≤ a) :
    truncRem a b = a % b := by
  unfold truncRem
  exact Int.tmod_eq_emod_of_nonneg ha

theorem truncRem_nonneg {a b : Int} (ha : 0 ≤ a) (hb : 0 < b) :
    0 ≤ truncRem a b := by
  rw [truncRem_eq_emod_of_nonneg ha]
  exact Int.emod_nonneg a (by omega)

theorem truncRem_lt {a b : Int} (ha : 0 ≤ a) (hb : 0 < b) :
    truncRem a b < b := by
  rw [truncRem_eq_emod_of_nonneg ha]
  exact Int.emod_lt_of_pos a hb

grind_pattern truncDiv_eq_ediv_of_nonneg => truncDiv a b
grind_pattern truncDiv_nonneg => truncDiv a b
grind_pattern truncDiv_le_self => truncDiv a b
grind_pattern truncRem_eq_emod_of_nonneg => truncRem a b
grind_pattern truncRem_nonneg => truncRem a b
grind_pattern truncRem_lt => truncRem a b

attribute [grind =] MirTyKind.inRange MirTyKind.intMin MirTyKind.intMax

/-- Any two integers in `[-3_000_000_000, 3_000_000_000]` multiply within signed 64-bit `Int` range. -/
theorem int_mul_inRange_of_abs_le (a b : Int)
    (ha0 : -3000000000 ≤ a) (ha1 : a ≤ 3000000000)
    (hb0 : -3000000000 ≤ b) (hb1 : b ≤ 3000000000) :
    -9223372036854775808 ≤ a * b ∧ a * b ≤ 9223372036854775807 := by
  have haNat : a.natAbs ≤ 3000000000 := by omega
  have hbNat : b.natAbs ≤ 3000000000 := by omega
  have hProd : a.natAbs * b.natAbs ≤ 3000000000 * 3000000000 := Nat.mul_le_mul haNat hbNat
  have hAbs : (a * b).natAbs ≤ 9000000000000000000 := by
    rw [Int.natAbs_mul]; exact Nat.le_trans hProd (by decide)
  omega

grind_pattern int_mul_inRange_of_abs_le => a * b

/-- Product of two non-negative integers is non-negative (indexed on `a * b` for `grind`). -/
theorem int_mul_nonneg {a b : Int} (ha : 0 ≤ a) (hb : 0 ≤ b) : 0 ≤ a * b := Int.mul_nonneg ha hb

grind_pattern int_mul_nonneg => a * b

/-- Wrapping a signed 64-bit integer already in range is the identity. -/
theorem wrap_int_of_inRange {x : Int}
    (hlo : MirTyKind.intMin .int ≤ x) (hhi : x ≤ MirTyKind.intMax .int) :
    MirTyKind.wrap .int x = x := by
  have hm : (2 : Int) ^ 64 = 18446744073709551616 := by decide
  have hhalf : (2 : Int) ^ (64 - 1) = 9223372036854775808 := by decide
  simp only [MirTyKind.wrap, MirTyKind.bitWidth, MirTyKind.isSignedInt, MirTyKind.intMin, MirTyKind.intMax,
             hm, hhalf, ↓reduceIte] at hlo hhi ⊢
  by_cases hx : 0 ≤ x
  · have hmod : x % 18446744073709551616 = x := Int.emod_eq_of_lt hx (by omega)
    simp only [hmod, show ¬(x < 0) by omega, ↓reduceIte, show ¬(x ≥ 9223372036854775808) by omega]
  · have hmod : x % 18446744073709551616 = x + 18446744073709551616 := by omega
    simp only [hmod, show ¬(x + 18446744073709551616 < 0) by omega, ↓reduceIte,
               show x + 18446744073709551616 ≥ 9223372036854775808 by omega]
    omega

grind_pattern wrap_int_of_inRange => MirTyKind.wrap .int x

/-- Wrapping an unsigned 64-bit integer already in range `[0, 2^64 - 1]` is the identity. -/
theorem wrap_uint64_of_inRange {x : Int}
    (hlo : 0 ≤ x) (hhi : x ≤ MirTyKind.intMax .uint64) :
    MirTyKind.wrap .uint64 x = x := by
  have hm : (2 : Int) ^ 64 = 18446744073709551616 := by decide
  simp only [MirTyKind.wrap, MirTyKind.bitWidth, MirTyKind.isSignedInt, MirTyKind.intMax,
             hm, Bool.false_eq_true, ↓reduceIte] at hlo hhi ⊢
  have hmod : x % 18446744073709551616 = x := Int.emod_eq_of_lt hlo (by omega)
  simp only [hmod, show ¬(x < 0) by omega, ↓reduceIte]

grind_pattern wrap_uint64_of_inRange => MirTyKind.wrap .uint64 x

/-- `MirTyKind.ofU64 .uint64 u` equals `(u.toNat : Int)`. -/
theorem ofU64_uint64_eq (u : UInt64) : MirTyKind.ofU64 .uint64 u = (u.toNat : Int) := by
  unfold MirTyKind.ofU64
  apply wrap_uint64_of_inRange
  · exact Int.natCast_nonneg u.toNat
  · have hlt : u.toNat < 2 ^ 64 := u.toBitVec.isLt
    simp only [MirTyKind.intMax]
    change (u.toNat : Int) ≤ 18446744073709551615
    omega

theorem ofU64_uint64_nonneg (u : UInt64) : 0 ≤ MirTyKind.ofU64 .uint64 u := by
  rw [ofU64_uint64_eq]
  exact Int.natCast_nonneg _

theorem ofU64_uint64_and_le_right (a b : UInt64) :
    MirTyKind.ofU64 .uint64 (a &&& b) ≤ (b.toNat : Int) := by
  rw [ofU64_uint64_eq, UInt64.toNat_and]
  exact Int.ofNat_le.mpr Nat.and_le_right

theorem ofU64_uint64_and_le_left (a b : UInt64) :
    MirTyKind.ofU64 .uint64 (a &&& b) ≤ (a.toNat : Int) := by
  rw [ofU64_uint64_eq, UInt64.toNat_and]
  exact Int.ofNat_le.mpr Nat.and_le_left

theorem toU64_toNat_of_inRange {x : Int} (hlo : 0 ≤ x) (hhi : x ≤ MirTyKind.intMax .uint64) :
    ((MirTyKind.toU64 x).toNat : Int) = x := by
  have hm : (2 : Int) ^ 64 = 18446744073709551616 := by decide
  simp only [MirTyKind.toU64, hm]
  simp only [MirTyKind.intMax] at hhi
  have hmod : x % 18446744073709551616 = x := Int.emod_eq_of_lt hlo (by omega)
  simp only [hmod, show ¬(x < 0) by omega, ↓reduceIte]
  have hlt : x.toNat < 2 ^ 64 := by omega
  have hnat : (UInt64.ofNat x.toNat).toNat = x.toNat := Nat.mod_eq_of_lt hlt
  omega

grind_pattern ofU64_uint64_nonneg => MirTyKind.ofU64 .uint64 u
grind_pattern ofU64_uint64_and_le_right => MirTyKind.ofU64 .uint64 (a &&& b)
grind_pattern ofU64_uint64_and_le_left => MirTyKind.ofU64 .uint64 (a &&& b)
grind_pattern toU64_toNat_of_inRange => MirTyKind.toU64 x

/-- Closed-form induction lemma for counted ascending loops with arbitrary positive step (`i = i + step`). -/
theorem runLoop_counted_up_step (n acc0 delta step : Int)
    (hn0 : 0 ≤ n) (hstep : 0 < step)
    (hnMax : n + step ≤ MirTyKind.intMax .int)
    (hStart : MirTyKind.inRange .int acc0)
    (hEnd : MirTyKind.inRange .int (acc0 + ((n + step - 1) / step) * delta))
    (fuel : Nat) (hFuel : n.toNat < fuel) :
    runLoop (fun p : Int × Int => decide (p.1 < n))
            (fun p : Int × Int =>
              Except.bind (chkAdd .int p.2 delta) fun acc' =>
              Except.bind (chkAdd .int p.1 step) fun i' =>
              Except.ok (i', acc'))
            fuel (0, acc0) =
    .ok (((n + step - 1) / step) * step, acc0 + ((n + step - 1) / step) * delta) := by
  let iters : Int := (n + step - 1) / step
  have hItersNonneg : 0 ≤ iters := Int.ediv_nonneg (by omega) (by omega)
  have hModLe : (n + step - 1) % step < step := Int.emod_lt_of_pos _ hstep
  have hModNonneg : 0 ≤ (n + step - 1) % step := Int.emod_nonneg _ (by omega)
  have hDivEq : step * iters + (n + step - 1) % step = n + step - 1 := Int.mul_ediv_add_emod (n + step - 1) step
  have hItersMulGe : n ≤ iters * step := by
    have : iters * step = step * iters := Int.mul_comm _ _
    omega
  have hItersMulLe : iters * step ≤ n + step - 1 := by
    have : iters * step = step * iters := Int.mul_comm _ _
    omega
  let Inv : Int × Int → Prop := fun p =>
    ∃ k : Int, 0 ≤ k ∧ k ≤ iters ∧ p.1 = k * step ∧ p.2 = acc0 + k * delta
  let meas : Int × Int → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 < n) = true →
      ∃ s', (Except.bind (chkAdd .int s.2 delta) fun acc' =>
             Except.bind (chkAdd .int s.1 step) fun i' =>
             Except.ok (i', acc')) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨k, hk0, hki, hiEq, haccEq⟩ hCond
    dsimp only at hiEq haccEq hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hkLt : k < iters := by
      by_cases h : k < iters
      · exact h
      · have h1 : iters ≤ k := by omega
        have h2 : iters * step ≤ k * step := Int.mul_le_mul_of_nonneg_right h1 (by omega)
        omega
    have hAccRange : MirTyKind.inRange .int (acc + delta) := by
      have hNext : acc + delta = acc0 + (k + 1) * delta := by
        rw [haccEq, Int.add_mul, Int.one_mul]; omega
      rw [hNext]
      exact linear_in_range acc0 delta (k + 1) iters _ _ (by omega) (by omega) hStart hEnd
    have hIRange : MirTyKind.inRange .int (i + step) := by
      have hi0 : 0 ≤ i := by rw [hiEq]; exact Int.mul_nonneg hk0 (by omega)
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢
      omega
    refine ⟨(i + step, acc + delta), ?_, ⟨k + 1, by omega, by omega, ?_, ?_⟩, ?_⟩
    · simp only [chkAdd_ok hAccRange, chkAdd_ok hIRange, Except.bind]
    · dsimp only; rw [hiEq, Int.add_mul, Int.one_mul]
    · dsimp only; rw [haccEq, Int.add_mul, Int.one_mul]; omega
    · dsimp [meas]; omega
  obtain ⟨kFuel, rfl⟩ : ∃ kFuel, fuel = kFuel + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, accFin⟩, hRun, ⟨kFin, hk0, hki, hiEq, haccEq⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep kFuel (0, acc0) ⟨0, Int.le_refl 0, hItersNonneg, by simp, by simp⟩
      (by dsimp [meas]; omega)
  dsimp only at hiEq haccEq hNotCond
  have hge : n ≤ iFin := by
    have h := of_decide_eq_false hNotCond
    omega
  have hkEq : kFin = iters := by
    by_cases h : kFin = iters
    · exact h
    · have hkLt : kFin + 1 ≤ iters := by omega
      have h1 : (kFin + 1) * step ≤ iters * step := Int.mul_le_mul_of_nonneg_right hkLt (by omega)
      rw [Int.add_mul, Int.one_mul] at h1
      omega
  subst hkEq
  rw [hRun, hiEq, haccEq]

/-- Closed-form induction lemma for counted descending loops with arbitrary positive step (`i = i - step`). -/
theorem runLoop_counted_down_step (start acc0 delta step : Int)
    (hs0 : 0 ≤ start) (hstep : 0 < step)
    (hsMin : MirTyKind.intMin .int ≤ -step)
    (hsMax : start ≤ MirTyKind.intMax .int)
    (hStart : MirTyKind.inRange .int acc0)
    (hEnd : MirTyKind.inRange .int (acc0 + ((start + step - 1) / step) * delta))
    (fuel : Nat) (hFuel : start.toNat < fuel) :
    runLoop (fun p : Int × Int => decide (p.1 > 0))
            (fun p : Int × Int =>
              Except.bind (chkAdd .int p.2 delta) fun acc' =>
              Except.bind (chkSub .int p.1 step) fun i' =>
              Except.ok (i', acc'))
            fuel (start, acc0) =
    .ok (start - ((start + step - 1) / step) * step, acc0 + ((start + step - 1) / step) * delta) := by
  let iters : Int := (start + step - 1) / step
  have hItersNonneg : 0 ≤ iters := Int.ediv_nonneg (by omega) (by omega)
  have hModLe : (start + step - 1) % step < step := Int.emod_lt_of_pos _ hstep
  have hModNonneg : 0 ≤ (start + step - 1) % step := Int.emod_nonneg _ (by omega)
  have hDivEq : step * iters + (start + step - 1) % step = start + step - 1 := Int.mul_ediv_add_emod (start + step - 1) step
  have hItersMulGe : start ≤ iters * step := by
    have : iters * step = step * iters := Int.mul_comm _ _
    omega
  have hItersMulLe : iters * step ≤ start + step - 1 := by
    have : iters * step = step * iters := Int.mul_comm _ _
    omega
  let Inv : Int × Int → Prop := fun p =>
    ∃ k : Int, 0 ≤ k ∧ k ≤ iters ∧ p.1 = start - k * step ∧ p.2 = acc0 + k * delta
  let meas : Int × Int → Nat := fun p => p.1.toNat
  have hStep : ∀ s, Inv s → decide (s.1 > 0) = true →
      ∃ s', (Except.bind (chkAdd .int s.2 delta) fun acc' =>
             Except.bind (chkSub .int s.1 step) fun i' =>
             Except.ok (i', acc')) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨k, hk0, hki, hiEq, haccEq⟩ hCond
    dsimp only at hiEq haccEq hCond
    have hgt : 0 < i := of_decide_eq_true hCond
    have hkLt : k < iters := by
      by_cases h : k < iters
      · exact h
      · have h1 : iters ≤ k := by omega
        have h2 : iters * step ≤ k * step := Int.mul_le_mul_of_nonneg_right h1 (by omega)
        omega
    have hAccRange : MirTyKind.inRange .int (acc + delta) := by
      have hNext : acc + delta = acc0 + (k + 1) * delta := by
        rw [haccEq, Int.add_mul, Int.one_mul]; omega
      rw [hNext]
      exact linear_in_range acc0 delta (k + 1) iters _ _ (by omega) (by omega) hStart hEnd
    have hIRange : MirTyKind.inRange .int (i - step) := by
      have hiLe : i ≤ start := by
        have hnn : 0 ≤ k * step := Int.mul_nonneg hk0 (by omega)
        omega
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hsMin hsMax ⊢
      omega
    refine ⟨(i - step, acc + delta), ?_, ⟨k + 1, by omega, by omega, ?_, ?_⟩, ?_⟩
    · simp only [chkAdd_ok hAccRange, chkSub_ok hIRange, Except.bind]
    · dsimp only; rw [hiEq, Int.add_mul, Int.one_mul]; omega
    · dsimp only; rw [haccEq, Int.add_mul, Int.one_mul]; omega
    · dsimp [meas]; omega
  obtain ⟨kFuel, rfl⟩ : ∃ kFuel, fuel = kFuel + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, accFin⟩, hRun, ⟨kFin, hk0, hki, hiEq, haccEq⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep kFuel (start, acc0) ⟨0, Int.le_refl 0, hItersNonneg, by simp, by simp⟩
      (by dsimp [meas]; omega)
  dsimp only at hiEq haccEq hNotCond
  have hle : iFin ≤ 0 := by
    have h := of_decide_eq_false hNotCond
    omega
  have hkEq : kFin = iters := by
    by_cases h : kFin = iters
    · exact h
    · have hkLt : kFin + 1 ≤ iters := by omega
      have h1 : (kFin + 1) * step ≤ iters * step := Int.mul_le_mul_of_nonneg_right hkLt (by omega)
      rw [Int.add_mul, Int.one_mul] at h1
      omega
  subst hkEq
  rw [hRun, hiEq, haccEq]

/-- Closed-form induction lemma for two-accumulator ascending loops (`for i in 0..n { a += d1; b += d2 }`). -/
theorem runLoop_counted_up_two_acc (n a0 b0 d1 d2 : Int)
    (hn0 : 0 ≤ n) (hnMax : n ≤ MirTyKind.intMax .int)
    (hA0 : MirTyKind.inRange .int a0)
    (hAEnd : MirTyKind.inRange .int (a0 + n * d1))
    (hB0 : MirTyKind.inRange .int b0)
    (hBEnd : MirTyKind.inRange .int (b0 + n * d2))
    (fuel : Nat) (hFuel : n.toNat < fuel) :
    runLoop (fun p : Int × (Int × Int) => decide (p.1 < n))
            (fun p : Int × (Int × Int) =>
              Except.bind (chkAdd .int p.2.1 d1) fun a' =>
              Except.bind (chkAdd .int p.2.2 d2) fun b' =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', (a', b')))
            fuel (0, (a0, b0)) = .ok (n, (a0 + n * d1, b0 + n * d2)) := by
  let Inv : Int × (Int × Int) → Prop := fun p =>
    0 ≤ p.1 ∧ p.1 ≤ n ∧ p.2.1 = a0 + p.1 * d1 ∧ p.2.2 = b0 + p.1 * d2
  let meas : Int × (Int × Int) → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 < n) = true →
      ∃ s', (Except.bind (chkAdd .int s.2.1 d1) fun a' =>
             Except.bind (chkAdd .int s.2.2 d2) fun b' =>
             Except.bind (chkAdd .int s.1 1) fun i' =>
             Except.ok (i', (a', b'))) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, ⟨a, b⟩⟩ ⟨hi0, hin, haEq, hbEq⟩ hCond
    dsimp only at hi0 hin haEq hbEq hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hARange : MirTyKind.inRange .int (a + d1) := by
      have hNext : a + d1 = a0 + (i + 1) * d1 := by rw [haEq, Int.add_mul, Int.one_mul]; omega
      rw [hNext]
      exact linear_in_range a0 d1 (i + 1) n _ _ (by omega) (by omega) hA0 hAEnd
    have hBRange : MirTyKind.inRange .int (b + d2) := by
      have hNext : b + d2 = b0 + (i + 1) * d2 := by rw [hbEq, Int.add_mul, Int.one_mul]; omega
      rw [hNext]
      exact linear_in_range b0 d2 (i + 1) n _ _ (by omega) (by omega) hB0 hBEnd
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢
      omega
    refine ⟨(i + 1, (a + d1, b + d2)), ?_, ⟨by omega, by omega, ?_, ?_⟩, ?_⟩
    · simp only [chkAdd_ok hARange, chkAdd_ok hBRange, chkAdd_ok hIRange, Except.bind]
    · dsimp only; rw [haEq, Int.add_mul, Int.one_mul]; omega
    · dsimp only; rw [hbEq, Int.add_mul, Int.one_mul]; omega
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, ⟨aFin, bFin⟩⟩, hRun, ⟨_, _, haFin, hbFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (0, (a0, b0)) ⟨Int.le_refl 0, hn0, by simp, by simp⟩ (by dsimp [meas]; omega)
  dsimp only at haFin hbFin hNotCond
  have hEq : iFin = n := by
    have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
    omega
  subst hEq
  rw [hRun, haFin, hbFin]

/-- Named equality predicate for `List.findIdx?` so `grind` E-matches without lambda heads. -/
def eqTarget {α : Type} [DecidableEq α] (target x : α) : Bool := decide (x = target)

/-- Helpers connecting `List.findIdx? (eqTarget target)` to bounds, element equality, and `List.contains`. -/
@[grind →] theorem findIdx?_eq_some_lt {α : Type} {xs : List α} {p : α → Bool} {idx : Nat}
    (h : xs.findIdx? p = some idx) :
    idx < xs.length := by
  exact (List.findIdx?_eq_some_iff_getElem.mp h).1

theorem findIdx?_eqTarget_some_getD {α : Type} [DecidableEq α] {xs : List α} {target dflt : α} {idx : Nat}
    (h : xs.findIdx? (eqTarget target) = some idx) :
    xs.getD idx dflt = target := by
  have ⟨hlt, hpred, _⟩ := List.findIdx?_eq_some_iff_getElem.mp h
  rw [List.getD_eq_getElem?_getD, List.getElem?_eq_getElem hlt]
  simpa [eqTarget] using hpred

theorem findIdx?_eqTarget_none_contains {α : Type} [DecidableEq α] [BEq α] [LawfulBEq α] {xs : List α} {target : α}
    (h : xs.findIdx? (eqTarget target) = none) :
    xs.contains target = false := by
  have hall := List.findIdx?_eq_none_iff.mp h
  cases hc : xs.contains target with
  | false => rfl
  | true =>
    have hmem : target ∈ xs := by simpa [List.contains_iff_mem] using hc
    have hfalse := hall target hmem
    simp [eqTarget] at hfalse

grind_pattern findIdx?_eqTarget_some_getD => xs.findIdx? (eqTarget target), xs.getD idx dflt
grind_pattern findIdx?_eqTarget_none_contains => xs.findIdx? (eqTarget target), xs.contains target

/-- Closed-form induction for early-return list membership loops (`for x in xs { if x == target { return true } }`). -/
theorem runLoopBreak_list_contains {α : Type} [DecidableEq α] [BEq α] [LawfulBEq α]
    (xs : List α) (target dflt : α)
    (hnMax : (xs.length : Int) ≤ MirTyKind.intMax .int)
    (fuel : Nat) (hFuel : xs.length < fuel) :
    runLoopBreak (fun p : Int => decide (p < (xs.length : Int)))
                 (fun p : Int =>
                   Except.bind (chkBounds p (xs.length : Int)) fun idx =>
                   if xs.getD idx.toNat dflt = target then
                     Except.ok (Sum.inl true)
                   else
                     Except.bind (chkAdd .int p 1) fun i' =>
                     Except.ok (Sum.inr i'))
                 fuel 0 =
    if xs.contains target then .ok (.inl true) else .ok (.inr (xs.length : Int)) := by
  let n : Int := (xs.length : Int)
  let Inv : Int → Prop := fun i =>
    0 ≤ i ∧ i ≤ n ∧ ∀ j : Nat, (hj : j < i.toNat) → (h : j < xs.length) → xs[j]'h ≠ target
  let PostRet : Bool → Prop := fun r => r = true ∧ xs.contains target = true
  let meas : Int → Nat := fun i => (n - i).toNat
  have hStep : ∀ s, Inv s → decide (s < n) = true →
      (∃ r, (Except.bind (chkBounds s n) fun idx =>
             if xs.getD idx.toNat dflt = target then
               Except.ok (Sum.inl true)
             else
               Except.bind (chkAdd .int s 1) fun i' =>
               Except.ok (Sum.inr i')) = .ok (.inl r) ∧ PostRet r) ∨
      (∃ s', (Except.bind (chkBounds s n) fun idx =>
              if xs.getD idx.toNat dflt = target then
                Except.ok (Sum.inl true)
              else
                Except.bind (chkAdd .int s 1) fun i' =>
                Except.ok (Sum.inr i')) = .ok (.inr s') ∧ Inv s' ∧ meas s' < meas s) := by
    intro i ⟨hi0, hin, hPrev⟩ hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hiNat : i.toNat < xs.length := by dsimp [n] at hlt; omega
    have hBnd : chkBounds i n = .ok i := by simp only [chkBounds, hi0, hlt, and_self, ↓reduceIte]
    have hGetD : xs.getD i.toNat dflt = xs[i.toNat]'hiNat := by
      simp [List.getD_eq_getElem?_getD, hiNat]
    by_cases hEq : xs.getD i.toNat dflt = target
    · left
      refine ⟨true, ?_, rfl, ?_⟩
      · simp only [hBnd, Except.bind, hEq, ↓reduceIte]
      · have hMem : target ∈ xs := by rw [← hEq, hGetD]; exact List.getElem_mem hiNat
        simpa [List.contains_iff_mem] using hMem
    · right
      have hIRange : MirTyKind.inRange .int (i + 1) := by
        simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢; omega
      refine ⟨i + 1, ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
      · simp only [hBnd, Except.bind, hEq, ↓reduceIte, chkAdd_ok hIRange]
      · intro j hj hlen
        by_cases hjEq : j = i.toNat
        · subst hjEq; rw [← hGetD]; exact hEq
        · exact hPrev j (by omega) hlen
      · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  rcases runLoopBreak_ind Inv PostRet meas _ _ hStep k 0
      ⟨Int.le_refl 0, Int.natCast_nonneg _, fun j hj _ => by omega⟩ (by dsimp [meas, n]; omega) with
      ⟨r, hRun, rfl, hCont⟩ | ⟨iFin, hRun, ⟨_, _, hAll⟩, hNotCond⟩
  · simp only [hCont, ↓reduceIte]; exact hRun
  · have hEq : iFin = n := by
      have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
      omega
    subst hEq
    have hNotCont : xs.contains target = false := by
      cases hc : xs.contains target with
      | false => rfl
      | true =>
        have hMem : target ∈ xs := by simpa [List.contains_iff_mem] using hc
        obtain ⟨j, hj, hGet⟩ := List.getElem_of_mem hMem
        have hjToNat : j < n.toNat := by dsimp [n]; omega
        exact False.elim (hAll j hjToNat hj hGet)
    simp only [hNotCont, Bool.false_eq_true, ↓reduceIte]; exact hRun

/-- Closed-form induction for early-return index-search loops (`while i < xs.length() { if xs[i] == target { return i }; i += 1 }`). -/
theorem runLoopBreak_list_find_idx {α Ret : Type} [DecidableEq α]
    (xs : List α) (target dflt : α) (mkRet : Int → Ret) (ty : MirTyKind)
    (hTy : ty = .int ∨ ty = .uint64)
    (hnMax : (xs.length : Int) ≤ MirTyKind.intMax .int)
    (fuel : Nat) (hFuel : xs.length < fuel) :
    runLoopBreak (fun p : Int => decide (p < (xs.length : Int)))
                 (fun p : Int =>
                   Except.bind (chkBounds (MirTyKind.wrap .int p) (xs.length : Int)) fun idx =>
                   if xs.getD idx.toNat dflt = target then
                     Except.ok (Sum.inl (mkRet p))
                   else
                     Except.bind (chkAdd ty p 1) fun i' =>
                     Except.ok (Sum.inr i'))
                 fuel 0 =
    match xs.findIdx? (eqTarget target) with
    | some idx => .ok (.inl (mkRet (idx : Int)))
    | none => .ok (.inr (xs.length : Int)) := by
  let n : Int := (xs.length : Int)
  let Inv : Int → Prop := fun i =>
    0 ≤ i ∧ i ≤ n ∧ ∀ j : Nat, (hj : j < i.toNat) → (h : j < xs.length) → xs[j]'h ≠ target
  let PostRet : Ret → Prop := fun r =>
    ∃ idx : Nat, xs.findIdx? (eqTarget target) = some idx ∧ r = mkRet (idx : Int)
  let meas : Int → Nat := fun i => (n - i).toNat
  have hStep : ∀ s, Inv s → decide (s < n) = true →
      (∃ r, (Except.bind (chkBounds (MirTyKind.wrap .int s) n) fun idx =>
             if xs.getD idx.toNat dflt = target then
               Except.ok (Sum.inl (mkRet s))
             else
               Except.bind (chkAdd ty s 1) fun i' =>
               Except.ok (Sum.inr i')) = .ok (.inl r) ∧ PostRet r) ∨
      (∃ s', (Except.bind (chkBounds (MirTyKind.wrap .int s) n) fun idx =>
              if xs.getD idx.toNat dflt = target then
                Except.ok (Sum.inl (mkRet s))
              else
                Except.bind (chkAdd ty s 1) fun i' =>
                Except.ok (Sum.inr i')) = .ok (.inr s') ∧ Inv s' ∧ meas s' < meas s) := by
    intro i ⟨hi0, hin, hPrev⟩ hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hiNat : i.toNat < xs.length := by dsimp [n] at hlt; omega
    have hWrap : MirTyKind.wrap .int i = i := by
      apply wrap_int_of_inRange
      · simp only [MirTyKind.intMin]; omega
      · exact Int.le_trans (Int.le_of_lt hlt) hnMax
    have hBnd : chkBounds (MirTyKind.wrap .int i) n = .ok i := by
      rw [hWrap]; simp only [chkBounds, hi0, hlt, and_self, ↓reduceIte]
    have hGetD : xs.getD i.toNat dflt = xs[i.toNat]'hiNat := by
      simp [List.getD_eq_getElem?_getD, hiNat]
    by_cases hEq : xs.getD i.toNat dflt = target
    · left
      have hFind : xs.findIdx? (eqTarget target) = some i.toNat := by
        rw [List.findIdx?_eq_some_iff_getElem]
        refine ⟨hiNat, ?_, ?_⟩
        · rw [← hGetD, hEq]; simp [eqTarget]
        · intro j hj
          have hne := hPrev j hj (by omega)
          simp [eqTarget, hne]
      have hCast : (i.toNat : Int) = i := by omega
      refine ⟨mkRet i, ?_, ⟨i.toNat, hFind, by rw [hCast]⟩⟩
      simp only [hBnd, Except.bind, hEq, ↓reduceIte]
    · right
      have hIRange : MirTyKind.inRange ty (i + 1) := by
        rcases hTy with rfl | rfl
        · simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢; omega
        · simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢; omega
      refine ⟨i + 1, ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
      · simp only [hBnd, Except.bind, hEq, ↓reduceIte, chkAdd_ok hIRange]
      · intro j hj hlen
        by_cases hjEq : j = i.toNat
        · subst hjEq; rw [← hGetD]; exact hEq
        · exact hPrev j (by omega) hlen
      · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  rcases runLoopBreak_ind Inv PostRet meas _ _ hStep k 0
      ⟨Int.le_refl 0, Int.natCast_nonneg _, fun j hj _ => by omega⟩ (by dsimp [meas, n]; omega) with
      ⟨r, hRun, idx, hFind, rfl⟩ | ⟨iFin, hRun, ⟨_, _, hAll⟩, hNotCond⟩
  · rw [hFind]; exact hRun
  · have hEq : iFin = n := by
      have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
      omega
    subst hEq
    have hNone : xs.findIdx? (eqTarget target) = none := by
      rw [List.findIdx?_eq_none_iff]
      intro x hx
      obtain ⟨j, hj, rfl⟩ := List.getElem_of_mem hx
      have hjToNat : j < n.toNat := by dsimp [n]; omega
      have hne := hAll j hjToNat hj
      simp [eqTarget, hne]
    rw [hNone]; exact hRun

/-- Closed-form induction for counted search loops with `break` (`for i in 0..n { if i == target { break } }`). -/
theorem runLoopBreak_search_range (n target : Int)
    (hn0 : 0 ≤ n) (hnMax : n ≤ MirTyKind.intMax .int)
    (fuel : Nat) (hFuel : n.toNat < fuel) :
    runLoopBreak (fun p : Int => decide (p < n))
                 (fun p : Int =>
                   if p = target then
                     Except.ok (Sum.inl p)
                   else
                     Except.bind (chkAdd .int p 1) fun i' =>
                     Except.ok (Sum.inr i'))
                 fuel 0 =
    if 0 ≤ target ∧ target < n then .ok (.inl target) else .ok (.inr n) := by
  let Inv : Int → Prop := fun i => 0 ≤ i ∧ i ≤ n ∧ ∀ j : Int, 0 ≤ j → j < i → j ≠ target
  let PostRet : Int → Prop := fun r => r = target ∧ 0 ≤ target ∧ target < n
  let meas : Int → Nat := fun i => (n - i).toNat
  have hStep : ∀ s, Inv s → decide (s < n) = true →
      (∃ r, (if s = target then Except.ok (Sum.inl s)
             else Except.bind (chkAdd .int s 1) fun i' => Except.ok (Sum.inr i')) = .ok (.inl r) ∧ PostRet r) ∨
      (∃ s', (if s = target then Except.ok (Sum.inl s)
              else Except.bind (chkAdd .int s 1) fun i' => Except.ok (Sum.inr i')) = .ok (.inr s') ∧ Inv s' ∧ meas s' < meas s) := by
    intro i ⟨hi0, hin, hPrev⟩ hCond
    have hlt : i < n := of_decide_eq_true hCond
    by_cases hEq : i = target
    · left
      refine ⟨i, ?_, hEq, by omega, by omega⟩
      simp [hEq]
    · right
      have hIRange : MirTyKind.inRange .int (i + 1) := by
        simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢; omega
      refine ⟨i + 1, ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
      · simp [hEq, chkAdd_ok hIRange, Except.bind]
      · intro j hj0 hjlt
        by_cases hjEq : j = i
        · subst hjEq; exact hEq
        · exact hPrev j hj0 (by omega)
      · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  rcases runLoopBreak_ind Inv PostRet meas _ _ hStep k 0
      ⟨Int.le_refl 0, hn0, fun _ hj0 hjlt => by omega⟩ (by dsimp [meas]; omega) with
      ⟨r, hRun, rfl, h0, hlt⟩ | ⟨iFin, hRun, ⟨_, _, hAll⟩, hNotCond⟩
  · simp only [h0, hlt, and_self, ↓reduceIte]; exact hRun
  · have hEq : iFin = n := by
      have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
      omega
    subst iFin
    have hNotIn : ¬ (0 ≤ target ∧ target < n) := by
      intro ⟨h0, hlt⟩
      exact hAll target h0 hlt rfl
    simp only [hNotIn, ↓reduceIte]; exact hRun

/-- Closed-form induction lemma for counted ascending range loops (`for i in a..b { acc = acc + delta }`)
    with arbitrary symbolic lower bound `a ≤ b`. -/
theorem runLoop_counted_range_linear (a b acc0 delta : Int)
    (hab : a ≤ b) (haMin : MirTyKind.intMin .int ≤ a) (hbMax : b ≤ MirTyKind.intMax .int)
    (hStart : MirTyKind.inRange .int acc0)
    (hEnd : MirTyKind.inRange .int (acc0 + (b - a) * delta))
    (fuel : Nat) (hFuel : (b - a).toNat < fuel) :
    runLoop (fun p : Int × Int => decide (p.1 < b))
            (fun p : Int × Int =>
              Except.bind (chkAdd .int p.2 delta) fun acc' =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', acc'))
            fuel (a, acc0) = .ok (b, acc0 + (b - a) * delta) := by
  let Inv : Int × Int → Prop := fun p => a ≤ p.1 ∧ p.1 ≤ b ∧ p.2 = acc0 + (p.1 - a) * delta
  let meas : Int × Int → Nat := fun p => (b - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 < b) = true →
      ∃ s', (Except.bind (chkAdd .int s.2 delta) fun acc' =>
             Except.bind (chkAdd .int s.1 1) fun i' =>
             Except.ok (i', acc')) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨hai, hib, hacc⟩ hCond
    dsimp only at hai hib hacc hCond
    have hlt : i < b := of_decide_eq_true hCond
    have hAccRange : MirTyKind.inRange .int (acc + delta) := by
      have hSub : i + 1 - a = (i - a) + 1 := by omega
      have hNext : acc + delta = acc0 + (i + 1 - a) * delta := by
        rw [hacc, hSub, Int.add_mul, Int.one_mul]; omega
      rw [hNext]
      exact linear_in_range acc0 delta (i + 1 - a) (b - a) _ _ (by omega) (by omega) hStart hEnd
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at haMin hbMax ⊢
      omega
    refine ⟨(i + 1, acc + delta), ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
    · simp only [chkAdd_ok hAccRange, chkAdd_ok hIRange, Except.bind]
    · dsimp only
      have hSub : i + 1 - a = (i - a) + 1 := by omega
      rw [hacc, hSub, Int.add_mul, Int.one_mul]; omega
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, accFin⟩, hRun, ⟨_, hibFin, hAccFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (a, acc0) ⟨Int.le_refl a, hab, by simp⟩ (by dsimp [meas]; omega)
  dsimp only at hibFin hAccFin hNotCond
  have hEq : iFin = b := by
    have hge : ¬ (iFin < b) := of_decide_eq_false hNotCond
    omega
  subst hEq
  rw [hRun, hAccFin]

/-- Closed-form induction lemma for counted ascending range loops with subtraction
    (`for i in a..b { acc = acc - delta }`). -/
theorem runLoop_counted_range_linear_sub (a b acc0 delta : Int)
    (hab : a ≤ b) (haMin : MirTyKind.intMin .int ≤ a) (hbMax : b ≤ MirTyKind.intMax .int)
    (hStart : MirTyKind.inRange .int acc0)
    (hEnd : MirTyKind.inRange .int (acc0 - (b - a) * delta))
    (fuel : Nat) (hFuel : (b - a).toNat < fuel) :
    runLoop (fun p : Int × Int => decide (p.1 < b))
            (fun p : Int × Int =>
              Except.bind (chkSub .int p.2 delta) fun acc' =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', acc'))
            fuel (a, acc0) = .ok (b, acc0 - (b - a) * delta) := by
  let Inv : Int × Int → Prop := fun p => a ≤ p.1 ∧ p.1 ≤ b ∧ p.2 = acc0 - (p.1 - a) * delta
  let meas : Int × Int → Nat := fun p => (b - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 < b) = true →
      ∃ s', (Except.bind (chkSub .int s.2 delta) fun acc' =>
             Except.bind (chkAdd .int s.1 1) fun i' =>
             Except.ok (i', acc')) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨hai, hib, hacc⟩ hCond
    dsimp only at hai hib hacc hCond
    have hlt : i < b := of_decide_eq_true hCond
    have hAccRange : MirTyKind.inRange .int (acc - delta) := by
      have hSub : i + 1 - a = (i - a) + 1 := by omega
      have hNext : acc - delta = acc0 + (i + 1 - a) * (-delta) := by
        rw [hacc, hSub, Int.mul_neg, Int.add_mul, Int.one_mul]; omega
      rw [hNext]
      have hEnd' : MirTyKind.inRange .int (acc0 + (b - a) * (-delta)) := by
        rw [Int.mul_neg]; exact hEnd
      exact linear_in_range acc0 (-delta) (i + 1 - a) (b - a) _ _ (by omega) (by omega) hStart hEnd'
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at haMin hbMax ⊢
      omega
    refine ⟨(i + 1, acc - delta), ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
    · simp only [chkSub_ok hAccRange, chkAdd_ok hIRange, Except.bind]
    · dsimp only
      have hSub : i + 1 - a = (i - a) + 1 := by omega
      rw [hacc, hSub, Int.add_mul, Int.one_mul]; omega
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, accFin⟩, hRun, ⟨_, hibFin, hAccFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (a, acc0) ⟨Int.le_refl a, hab, by simp⟩ (by dsimp [meas]; omega)
  dsimp only at hibFin hAccFin hNotCond
  have hEq : iFin = b := by
    have hge : ¬ (iFin < b) := of_decide_eq_false hNotCond
    omega
  subst hEq
  rw [hRun, hAccFin]

/-- Closed-form induction lemma for inclusive counted loops (`while i ≤ n { acc = acc + delta; i = i + 1 }`). -/
theorem runLoop_counted_up_le_linear (a n acc0 delta : Int)
    (han : a ≤ n + 1) (haMin : MirTyKind.intMin .int ≤ a) (hnMax : n + 1 ≤ MirTyKind.intMax .int)
    (hStart : MirTyKind.inRange .int acc0)
    (hEnd : MirTyKind.inRange .int (acc0 + (n + 1 - a) * delta))
    (fuel : Nat) (hFuel : (n + 1 - a).toNat < fuel) :
    runLoop (fun p : Int × Int => decide (p.1 ≤ n))
            (fun p : Int × Int =>
              Except.bind (chkAdd .int p.2 delta) fun acc' =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', acc'))
            fuel (a, acc0) = .ok (n + 1, acc0 + (n + 1 - a) * delta) := by
  let Inv : Int × Int → Prop := fun p => a ≤ p.1 ∧ p.1 ≤ n + 1 ∧ p.2 = acc0 + (p.1 - a) * delta
  let meas : Int × Int → Nat := fun p => (n + 1 - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 ≤ n) = true →
      ∃ s', (Except.bind (chkAdd .int s.2 delta) fun acc' =>
             Except.bind (chkAdd .int s.1 1) fun i' =>
             Except.ok (i', acc')) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨hai, hin, hacc⟩ hCond
    dsimp only at hai hin hacc hCond
    have hle : i ≤ n := of_decide_eq_true hCond
    have hAccRange : MirTyKind.inRange .int (acc + delta) := by
      have hSub : i + 1 - a = (i - a) + 1 := by omega
      have hNext : acc + delta = acc0 + (i + 1 - a) * delta := by
        rw [hacc, hSub, Int.add_mul, Int.one_mul]; omega
      rw [hNext]
      exact linear_in_range acc0 delta (i + 1 - a) (n + 1 - a) _ _ (by omega) (by omega) hStart hEnd
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at haMin hnMax ⊢
      omega
    refine ⟨(i + 1, acc + delta), ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
    · simp only [chkAdd_ok hAccRange, chkAdd_ok hIRange, Except.bind]
    · dsimp only
      have hSub : i + 1 - a = (i - a) + 1 := by omega
      rw [hacc, hSub, Int.add_mul, Int.one_mul]; omega
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, accFin⟩, hRun, ⟨_, hinFin, hAccFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (a, acc0) ⟨Int.le_refl a, han, by simp⟩ (by dsimp [meas]; omega)
  dsimp only at hinFin hAccFin hNotCond
  have hEq : iFin = n + 1 := by
    have hgt : ¬ (iFin ≤ n) := of_decide_eq_false hNotCond
    omega
  subst hEq
  rw [hRun, hAccFin]

/-- Closed-form induction lemma for nested counted ascending loops
    (`for i in 0..n { for j in 0..m { acc = acc + delta } }`), proving exact closed form
    `acc0 + n * (m * delta)` and absence of integer overflow on every inner and outer step. -/
theorem runLoop_nested_up_linear (n m acc0 delta : Int)
    (hn0 : 0 ≤ n) (hnMax : n ≤ MirTyKind.intMax .int)
    (hm0 : 0 ≤ m) (hmMax : m ≤ MirTyKind.intMax .int)
    (hStart : MirTyKind.inRange .int acc0)
    (hEnd : MirTyKind.inRange .int (acc0 + n * (m * delta)))
    (fuelOuter fuelInner : Nat) (hFuelOuter : n.toNat < fuelOuter) (hFuelInner : m.toNat < fuelInner) :
    runLoop (fun lp_0 : Int × Int => decide (lp_0.1 < n))
            (fun lp_0 : Int × Int =>
              Except.bind
                (runLoop (fun lp_1 : Int × Int => decide (lp_1.1 < m))
                         (fun lp_1 : Int × Int =>
                           Except.bind (chkAdd .int lp_1.2 delta) fun v_0 =>
                           Except.bind (chkAdd .int lp_1.1 1) fun v_1 =>
                           Except.ok (v_1, v_0))
                         fuelInner (0, lp_0.2))
                fun res =>
                  Except.bind (chkAdd .int lp_0.1 1) fun v_3 =>
                  Except.ok (v_3, res.2))
            fuelOuter (0, acc0) = .ok (n, acc0 + n * (m * delta)) := by
  let Inv : Int × Int → Prop := fun p => 0 ≤ p.1 ∧ p.1 ≤ n ∧ p.2 = acc0 + p.1 * (m * delta)
  let meas : Int × Int → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 < n) = true →
      ∃ s', (Except.bind
              (runLoop (fun lp_1 : Int × Int => decide (lp_1.1 < m))
                       (fun lp_1 : Int × Int =>
                         Except.bind (chkAdd .int lp_1.2 delta) fun v_0 =>
                         Except.bind (chkAdd .int lp_1.1 1) fun v_1 =>
                         Except.ok (v_1, v_0))
                       fuelInner (0, s.2))
              fun res =>
                Except.bind (chkAdd .int s.1 1) fun v_3 =>
                Except.ok (v_3, res.2)) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨hi0, hin, hacc⟩ hCond
    dsimp only at hi0 hin hacc hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hAccIn : MirTyKind.inRange .int acc := by
      rw [hacc]
      exact linear_in_range acc0 (m * delta) i n _ _ hi0 hin hStart hEnd
    have hAccNext : acc + m * delta = acc0 + (i + 1) * (m * delta) := by
      rw [hacc, Int.add_mul, Int.one_mul]; omega
    have hAccNextIn : MirTyKind.inRange .int (acc + m * delta) := by
      rw [hAccNext]
      exact linear_in_range acc0 (m * delta) (i + 1) n _ _ (by omega) (by omega) hStart hEnd
    have hInner := runLoop_counted_up_linear m acc delta hm0 hmMax hAccIn hAccNextIn fuelInner hFuelInner
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢
      omega
    refine ⟨(i + 1, acc + m * delta), ?_, ⟨by omega, by omega, hAccNext⟩, ?_⟩
    · rw [hInner]; simp only [Except.bind, chkAdd_ok hIRange]
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuelOuter = k + 1 := ⟨fuelOuter - 1, by omega⟩
  obtain ⟨⟨iFin, accFin⟩, hRun, ⟨_, hinFin, hAccFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (0, acc0) ⟨Int.le_refl 0, hn0, by simp⟩ (by dsimp [meas]; omega)
  dsimp only at hinFin hAccFin hNotCond
  have hEq : iFin = n := by
    have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
    omega
  subst hEq
  rw [hRun, hAccFin]

/-- Closed-form induction lemma for list-copy loops (`for x in xs { out.append(x) }`). -/
theorem runLoop_list_append_copy {α : Type} (xs out0 : List α) (dflt : α)
    (hnMax : (xs.length : Int) ≤ MirTyKind.intMax .int)
    (fuel : Nat) (hFuel : xs.length < fuel) :
    runLoop (fun p : Int × List α => decide (p.1 < (xs.length : Int)))
            (fun p : Int × List α =>
              Except.bind (chkBounds p.1 (xs.length : Int)) fun idx =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', p.2 ++ [xs.getD idx.toNat dflt]))
            fuel (0, out0) = .ok ((xs.length : Int), out0 ++ xs) := by
  let n : Int := (xs.length : Int)
  let Inv : Int × List α → Prop := fun p => 0 ≤ p.1 ∧ p.1 ≤ n ∧ p.2 = out0 ++ xs.take p.1.toNat
  let meas : Int × List α → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 < n) = true →
      ∃ s', (Except.bind (chkBounds s.1 n) fun idx =>
             Except.bind (chkAdd .int s.1 1) fun i' =>
             Except.ok (i', s.2 ++ [xs.getD idx.toNat dflt])) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, out⟩ ⟨hi0, hin, hout⟩ hCond
    dsimp only at hi0 hin hout hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hiNat : i.toNat < xs.length := by dsimp [n] at hlt; omega
    have hBnd : chkBounds i n = .ok i := by simp only [chkBounds, hi0, hlt, and_self, ↓reduceIte]
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢
      dsimp [n] at hlt; omega
    have hTake : xs.take (i + 1).toNat = xs.take i.toNat ++ [xs.getD i.toNat dflt] := by
      have hToNat : (i + 1).toNat = i.toNat + 1 := by omega
      rw [hToNat, List.take_add_one, List.getElem?_eq_getElem hiNat]
      simp [List.getD_eq_getElem?_getD, hiNat]
    refine ⟨(i + 1, out ++ [xs.getD i.toNat dflt]), ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
    · simp only [hBnd, chkAdd_ok hIRange, Except.bind]
    · dsimp only; rw [hout, hTake, List.append_assoc]
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, outFin⟩, hRun, ⟨_, hinFin, hOutFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (0, out0) ⟨Int.le_refl 0, Int.natCast_nonneg _, by simp⟩ (by dsimp [meas, n]; omega)
  dsimp only at hinFin hOutFin hNotCond
  have hEq : iFin = n := by
    have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
    omega
  subst hEq
  have hTakeAll : xs.take n.toNat = xs := by simp [n]
  rw [hTakeAll] at hOutFin
  rw [hRun, hOutFin]

/-- Closed-form induction lemma for set-collection loops (`for x in xs { s.add(x) }`). -/
theorem runLoop_list_set_add {α : Type} [BEq α] (xs : List α) (s0 : MsSet α) (dflt : α)
    (hnMax : (xs.length : Int) ≤ MirTyKind.intMax .int)
    (fuel : Nat) (hFuel : xs.length < fuel) :
    runLoop (fun p : Int × MsSet α => decide (p.1 < (xs.length : Int)))
            (fun p : Int × MsSet α =>
              Except.bind (chkBounds p.1 (xs.length : Int)) fun idx =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', MsSet.add p.2 (xs.getD idx.toNat dflt)))
            fuel (0, s0) = .ok ((xs.length : Int), xs.foldl MsSet.add s0) := by
  let n : Int := (xs.length : Int)
  let Inv : Int × MsSet α → Prop := fun p => 0 ≤ p.1 ∧ p.1 ≤ n ∧ p.2 = (xs.take p.1.toNat).foldl MsSet.add s0
  let meas : Int × MsSet α → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 < n) = true →
      ∃ s', (Except.bind (chkBounds s.1 n) fun idx =>
             Except.bind (chkAdd .int s.1 1) fun i' =>
             Except.ok (i', MsSet.add s.2 (xs.getD idx.toNat dflt))) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, st⟩ ⟨hi0, hin, hst⟩ hCond
    dsimp only at hi0 hin hst hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hiNat : i.toNat < xs.length := by dsimp [n] at hlt; omega
    have hBnd : chkBounds i n = .ok i := by simp only [chkBounds, hi0, hlt, and_self, ↓reduceIte]
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢
      dsimp [n] at hlt; omega
    have hTake : xs.take (i + 1).toNat = xs.take i.toNat ++ [xs.getD i.toNat dflt] := by
      have hToNat : (i + 1).toNat = i.toNat + 1 := by omega
      rw [hToNat, List.take_add_one, List.getElem?_eq_getElem hiNat]
      simp [List.getD_eq_getElem?_getD, hiNat]
    refine ⟨(i + 1, MsSet.add st (xs.getD i.toNat dflt)), ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
    · simp only [hBnd, chkAdd_ok hIRange, Except.bind]
    · dsimp only; rw [hTake, List.foldl_append, List.foldl_cons, List.foldl_nil, hst]
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, stFin⟩, hRun, ⟨_, hinFin, hStFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (0, s0) ⟨Int.le_refl 0, Int.natCast_nonneg _, by simp⟩ (by dsimp [meas, n]; omega)
  dsimp only at hinFin hStFin hNotCond
  have hEq : iFin = n := by
    have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
    omega
  subst hEq
  have hTakeAll : xs.take n.toNat = xs := by simp [n]
  rw [hTakeAll] at hStFin
  rw [hRun, hStFin]

/-- Closed-form induction lemma for constant-fill list loops (`for i in 0..n { out.append(v) }`). -/
theorem runLoop_counted_up_list_append_const {α : Type} (n : Int) (out0 : List α) (v : α)
    (hn0 : 0 ≤ n) (hnMax : n ≤ MirTyKind.intMax .int)
    (fuel : Nat) (hFuel : n.toNat < fuel) :
    runLoop (fun p : Int × List α => decide (p.1 < n))
            (fun p : Int × List α =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', p.2 ++ [v]))
            fuel (0, out0) = .ok (n, out0 ++ List.replicate n.toNat v) := by
  let Inv : Int × List α → Prop := fun p => 0 ≤ p.1 ∧ p.1 ≤ n ∧ p.2 = out0 ++ List.replicate p.1.toNat v
  let meas : Int × List α → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ s, Inv s → decide (s.1 < n) = true →
      ∃ s', (Except.bind (chkAdd .int s.1 1) fun i' =>
             Except.ok (i', s.2 ++ [v])) = .ok s' ∧ Inv s' ∧ meas s' < meas s := by
    intro ⟨i, out⟩ ⟨hi0, hin, hout⟩ hCond
    dsimp only at hi0 hin hout hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢
      omega
    have hRep : List.replicate (i + 1).toNat v = List.replicate i.toNat v ++ [v] := by
      have hToNat : (i + 1).toNat = i.toNat + 1 := by omega
      rw [hToNat, List.replicate_succ']
    refine ⟨(i + 1, out ++ [v]), ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
    · simp only [chkAdd_ok hIRange, Except.bind]
    · dsimp only; rw [hout, hRep, List.append_assoc]
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  obtain ⟨⟨iFin, outFin⟩, hRun, ⟨_, hinFin, hOutFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (0, out0) ⟨Int.le_refl 0, hn0, by simp⟩ (by dsimp [meas]; omega)
  dsimp only at hinFin hOutFin hNotCond
  have hEq : iFin = n := by
    have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
    omega
  subst hEq
  rw [hRun, hOutFin]

/-- Generic lens induction lemma for counted loops updating any integer field of any record type
    (`for i in 0..n { self.f = self.f + delta }`). -/
theorem runLoop_counted_up_field_add {S : Type} (get : S → Int) (set : S → Int → S)
    (hGetSet : ∀ s x, get (set s x) = x)
    (hSetSet : ∀ s x y, set (set s x) y = set s y)
    (hSetGet : ∀ s, set s (get s) = s)
    (n : Int) (s0 : S) (delta : Int)
    (hn0 : 0 ≤ n) (hnMax : n ≤ MirTyKind.intMax .int)
    (hStart : MirTyKind.inRange .int (get s0))
    (hEnd : MirTyKind.inRange .int (get s0 + n * delta))
    (fuel : Nat) (hFuel : n.toNat < fuel) :
    runLoop (fun p : Int × S => decide (p.1 < n))
            (fun p : Int × S =>
              Except.bind (chkAdd .int (get p.2) delta) fun v' =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', set p.2 v'))
            fuel (0, s0) = .ok (n, set s0 (get s0 + n * delta)) := by
  let Inv : Int × S → Prop := fun p => 0 ≤ p.1 ∧ p.1 ≤ n ∧ p.2 = set s0 (get s0 + p.1 * delta)
  let meas : Int × S → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ st, Inv st → decide (st.1 < n) = true →
      ∃ st', (Except.bind (chkAdd .int (get st.2) delta) fun v' =>
              Except.bind (chkAdd .int st.1 1) fun i' =>
              Except.ok (i', set st.2 v')) = .ok st' ∧ Inv st' ∧ meas st' < meas st := by
    intro ⟨i, s⟩ ⟨hi0, hin, hs⟩ hCond
    dsimp only at hi0 hin hs hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hGetS : get s = get s0 + i * delta := by rw [hs, hGetSet]
    have hNextVal : get s + delta = get s0 + (i + 1) * delta := by
      rw [hGetS, Int.add_mul, Int.one_mul]; omega
    have hVRange : MirTyKind.inRange .int (get s + delta) := by
      rw [hNextVal]
      exact linear_in_range (get s0) delta (i + 1) n _ _ (by omega) (by omega) hStart hEnd
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢
      omega
    refine ⟨(i + 1, set s (get s + delta)), ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
    · simp only [chkAdd_ok hVRange, chkAdd_ok hIRange, Except.bind]
    · dsimp only; rw [hs, hSetSet, ← hs, hNextVal]
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  have hInit : Inv (0, s0) := ⟨Int.le_refl 0, hn0, by simp [hSetGet]⟩
  obtain ⟨⟨iFin, sFin⟩, hRun, ⟨_, hinFin, hSFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (0, s0) hInit (by dsimp [meas]; omega)
  dsimp only at hinFin hSFin hNotCond
  have hEq : iFin = n := by
    have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
    omega
  subst hEq
  rw [hRun, hSFin]

/-- Generic lens induction lemma for counted loops subtracting from any integer field of any record type
    (`for i in 0..n { self.f = self.f - delta }`). -/
theorem runLoop_counted_up_field_sub {S : Type} (get : S → Int) (set : S → Int → S)
    (hGetSet : ∀ s x, get (set s x) = x)
    (hSetSet : ∀ s x y, set (set s x) y = set s y)
    (hSetGet : ∀ s, set s (get s) = s)
    (n : Int) (s0 : S) (delta : Int)
    (hn0 : 0 ≤ n) (hnMax : n ≤ MirTyKind.intMax .int)
    (hStart : MirTyKind.inRange .int (get s0))
    (hEnd : MirTyKind.inRange .int (get s0 - n * delta))
    (fuel : Nat) (hFuel : n.toNat < fuel) :
    runLoop (fun p : Int × S => decide (p.1 < n))
            (fun p : Int × S =>
              Except.bind (chkSub .int (get p.2) delta) fun v' =>
              Except.bind (chkAdd .int p.1 1) fun i' =>
              Except.ok (i', set p.2 v'))
            fuel (0, s0) = .ok (n, set s0 (get s0 - n * delta)) := by
  let Inv : Int × S → Prop := fun p => 0 ≤ p.1 ∧ p.1 ≤ n ∧ p.2 = set s0 (get s0 - p.1 * delta)
  let meas : Int × S → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ st, Inv st → decide (st.1 < n) = true →
      ∃ st', (Except.bind (chkSub .int (get st.2) delta) fun v' =>
              Except.bind (chkAdd .int st.1 1) fun i' =>
              Except.ok (i', set st.2 v')) = .ok st' ∧ Inv st' ∧ meas st' < meas st := by
    intro ⟨i, s⟩ ⟨hi0, hin, hs⟩ hCond
    dsimp only at hi0 hin hs hCond
    have hlt : i < n := of_decide_eq_true hCond
    have hGetS : get s = get s0 - i * delta := by rw [hs, hGetSet]
    have hNextVal : get s - delta = get s0 - (i + 1) * delta := by
      rw [hGetS, Int.add_mul, Int.one_mul]; omega
    have hVRange : MirTyKind.inRange .int (get s - delta) := by
      have hNeg : get s - delta = get s0 + (i + 1) * (-delta) := by
        rw [hNextVal, Int.mul_neg]; omega
      rw [hNeg]
      have hEnd' : MirTyKind.inRange .int (get s0 + n * (-delta)) := by
        rw [Int.mul_neg]; exact hEnd
      exact linear_in_range (get s0) (-delta) (i + 1) n _ _ (by omega) (by omega) hStart hEnd'
    have hIRange : MirTyKind.inRange .int (i + 1) := by
      simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] at hnMax ⊢
      omega
    refine ⟨(i + 1, set s (get s - delta)), ?_, ⟨by omega, by omega, ?_⟩, ?_⟩
    · simp only [chkSub_ok hVRange, chkAdd_ok hIRange, Except.bind]
    · dsimp only; rw [hs, hSetSet, ← hs, hNextVal]
    · dsimp [meas]; omega
  obtain ⟨k, rfl⟩ : ∃ k, fuel = k + 1 := ⟨fuel - 1, by omega⟩
  have hInit : Inv (0, s0) := ⟨Int.le_refl 0, hn0, by simp [hSetGet]⟩
  obtain ⟨⟨iFin, sFin⟩, hRun, ⟨_, hinFin, hSFin⟩, hNotCond⟩ :=
    runLoop_ind Inv meas _ _ hStep k (0, s0) hInit (by dsimp [meas]; omega)
  dsimp only at hinFin hSFin hNotCond
  have hEq : iFin = n := by
    have hge : ¬ (iFin < n) := of_decide_eq_false hNotCond
    omega
  subst hEq
  rw [hRun, hSFin]

/-- Law preservation combinator for `fn var T.*` methods: either the method returns `.ok (s', _)`
    with postcondition `P s'`, or it rejects invalid input via `require()`. Hoisting `if` outside
    `lawOk` via `lawOk_ite` avoids deep `match`-over-`if` kernel splitters. -/
def lawOk {T R : Type} (e : Except String (T × R)) (P : T → Prop) : Prop :=
  match e with
  | .ok (s', _) => P s'
  | .error msg => msg = "require() precondition failed"

@[simp] theorem lawOk_ok {T R : Type} (s : T) (r : R) (P : T → Prop) :
    lawOk (.ok (s, r)) P = P s := rfl

@[simp] theorem lawOk_error {T R : Type} (msg : String) (P : T → Prop) :
    lawOk (.error msg : Except String (T × R)) P = (msg = "require() precondition failed") := rfl

@[simp] theorem lawOk_ite {T R : Type} (c : Prop) [Decidable c]
    (a b : Except String (T × R)) (P : T → Prop) :
    lawOk (if c then a else b) P = if c then lawOk a P else lawOk b P := by
  split <;> rfl

/-- Maps a callee's `require()` failure to a distinct error so a caller cannot vacuously satisfy
    `lawOk`, `constructor_*`, or `precondSafe_*` by violating a callee's precondition. -/
def msCall {α : Type} (e : Except String α) : Except String α :=
  match e with
  | .ok v => .ok v
  | .error msg =>
    if msg == "require() precondition failed" then .error "callee precondition failed"
    else .error msg

@[simp] theorem msCall_ok {α : Type} (v : α) : msCall (.ok v) = .ok v := rfl

@[simp] theorem msCall_error_require {α : Type} :
    msCall (.error "require() precondition failed" : Except String α) =
      .error "callee precondition failed" := rfl

@[simp] theorem msCall_error_callee {α : Type} :
    msCall (.error "callee precondition failed" : Except String α) =
      .error "callee precondition failed" := rfl

theorem msCall_error {α : Type} (msg : String) :
    msCall (.error msg : Except String α) =
      if msg == "require() precondition failed" then .error "callee precondition failed"
      else .error msg := rfl

@[simp] theorem msCall_ite {α : Type} (c : Prop) [Decidable c] (a b : Except String α) :
    msCall (if c then a else b) = if c then msCall a else msCall b := by
  split <;> rfl

@[simp] theorem msCall_bind {α β : Type} (e : Except String α) (f : α → Except String β) :
    msCall (Except.bind e f) = Except.bind (msCall e) (fun a => msCall (f a)) := by
  cases e with
  | ok a => rfl
  | error msg =>
    simp only [msCall, Except.bind]
    split <;> rfl

@[simp] theorem msCall_error_bind {α β : Type} (msg : String) (f : α → Except String β) :
    Except.bind (msCall (.error msg)) f = msCall (.error msg) := by
  simp only [msCall]
  split <;> rfl

@[simp] theorem msCall_isOk {α : Type} (e : Except String α) :
    (msCall e).isOk = e.isOk := by
  cases e with
  | ok _ => rfl
  | error msg => simp only [msCall]; split <;> rfl

@[simp] theorem msCall_error_ne_ok {α : Type} (msg : String) (v : α) :
    (msCall (.error msg) = .ok v) ↔ False := by
  simp only [msCall]; split <;> simp

/-- Helper tactic discharging the arithmetic & lens side-goals of counted-loop induction rewrites. -/
macro "ms_loop_side" : tactic =>
  `(tactic| (
    first
    | omega
    | (intro _s; rfl)
    | (intro _s _x; rfl)
    | (intro _s _x _y; rfl)
    | (exact Or.inl rfl)
    | (exact Or.inr rfl)
    | (simp only [MirTyKind.intMin, MirTyKind.intMax] <;> (first | omega | grind))
    | (apply triangular_in_range <;> omega)
    | (apply mul_sub_one_nonneg; omega)
    | (apply Int.mul_nonneg <;> omega)
    | (simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] <;> (first | omega | grind))
  ))

/-- Single-step rewrite dispatcher for counted/collection/field/nested loop induction. -/
macro "ms_loop_rw" : tactic =>
  `(tactic| (
    first
    | rw [wrap_int_of_inRange] at *
    | rw [wrap_uint64_of_inRange] at *
    | rw [runLoop_nested_up_linear] at *
    | rw [runLoop_counted_up_linear] at *
    | rw [runLoop_counted_up_linear_sub] at *
    | rw [runLoop_counted_range_linear] at *
    | rw [runLoop_counted_range_linear_sub] at *
    | rw [runLoop_counted_up_le_linear] at *
    | rw [runLoop_counted_down_linear] at *
    | rw [runLoop_counted_up_triangular] at *
    | rw [runLoop_counted_up_step] at *
    | rw [runLoop_counted_down_step] at *
    | rw [runLoop_counted_up_two_acc] at *
    | rw [runLoop_list_count_add] at *
    | rw [runLoop_list_append_copy] at *
    | rw [runLoop_list_set_add] at *
    | rw [runLoop_counted_up_list_append_const] at *
    | rw [runLoop_counted_up_field_add] at *
    | rw [runLoop_counted_up_field_sub] at *
    | rw [runLoopBreak_list_find_idx] at *
    | rw [runLoopBreak_search_range] at *
  ))

/-- Fast checked-op rewrite dispatcher that backtracks cleanly across `chkSub`/`chkAdd`/`chkMul`
    when a side condition fails (e.g. nonlinear products or bound variables under lambdas). -/
macro "ms_chk_step" : tactic =>
  `(tactic| (
    first
    | (focus (rw [chkSub_ok] at *; rotate_left; ms_loop_side))
    | (focus (rw [chkAdd_ok] at *; rotate_left; ms_loop_side))
    | (focus (rw [chkMul_ok] at *; rotate_left; ms_loop_side))
  ))

/-- O(1) outer `if`-splitting lemmas that avoid `split`'s internal `simp` blowup on deeply nested
    `if`/`Except.bind` trees. -/
theorem ite_prop_of_split {c : Prop} [Decidable c] {a b : Prop}
    (ht : c → a) (hf : ¬c → b) :
    if c then a else b := by
  by_cases h : c <;> simp [h, ht, hf]

theorem ite_eq_of_split {α : Type} {c : Prop} [Decidable c] {a b rhs : α}
    (ht : c → a = rhs) (hf : ¬c → b = rhs) :
    (if c then a else b) = rhs := by
  by_cases h : c <;> simp [h, ht, hf]

theorem ite_bind_eq_of_split {ε α β : Type} {c : Prop} [Decidable c] {a b : Except ε α}
    {f : α → Except ε β} {rhs : Except ε β}
    (ht : c → Except.bind a f = rhs) (hf : ¬c → Except.bind b f = rhs) :
    Except.bind (if c then a else b) f = rhs := by
  by_cases h : c <;> simp [h, ht, hf]

theorem lawOk_ite_of_split {T R : Type} {c : Prop} [Decidable c] {a b : Except String (T × R)} {P : T → Prop}
    (ht : c → lawOk a P) (hf : ¬c → lawOk b P) :
    lawOk (if c then a else b) P := by
  by_cases h : c <;> simp [h, ht, hf]

theorem except_isOk_ite_of_split {α : Type} {c : Prop} [Decidable c] {a b : Except String α}
    (ht : c → a.isOk = true) (hf : ¬c → b.isOk = true) :
    (if c then a else b).isOk = true := by
  by_cases h : c <;> simp [h, ht, hf]

theorem app2_ite_of_split {α : Type} {β γ : Sort _} {c : Prop} [Decidable c] {a b : α}
    {f : α → β → γ → Prop} {x : β} {y : γ}
    (ht : c → f a x y) (hf : ¬c → f b x y) :
    f (if c then a else b) x y := by
  by_cases h : c <;> simp [h, ht, hf]

theorem app2_ite_bind_of_split {ε α δ : Type} {β γ : Sort _} {c : Prop} [Decidable c]
    {a b : Except ε α} {k : α → Except ε δ}
    {f : Except ε δ → β → γ → Prop} {x : β} {y : γ}
    (ht : c → f (Except.bind a k) x y) (hf : ¬c → f (Except.bind b k) x y) :
    f (Except.bind (if c then a else b) k) x y := by
  by_cases h : c <;> simp [h, ht, hf]

/-- Recursive branch-pruning tactic for acyclic/branching goals after checked-op unfolding. -/
syntax "ms_tree_acyclic" : tactic
macro_rules
  | `(tactic| ms_tree_acyclic) => `(tactic| (
      first
      | (with_reducible rfl)
      | (exact True.intro)
      | assumption
      | (symm; assumption)
      | contradiction
      | omega
      | (rw [wrap_int_of_inRange] at * <;>
           first
           | ms_loop_side
           | all_goals ms_tree_acyclic)
      | (rw [wrap_uint64_of_inRange] at * <;>
           first
           | ms_loop_side
           | all_goals ms_tree_acyclic)
      | (rw [truncDiv_eq_ediv_of_nonneg] at * <;>
           first
           | ms_loop_side
           | all_goals ms_tree_acyclic)
      | (split at * <;> (
           try simp only [except_bind_assoc, except_bind_ok, except_bind_err, lawOk_ite, lawOk_ok, lawOk_error,
                          msCall_ok, msCall_error_require, msCall_error_callee,
                          msCall_error_bind, msCall_isOk, msCall_error_ne_ok, msCall_ite, msCall_bind,
                          Except.isOk, Except.toBool, Except.error.injEq, Except.ok.injEq,
                          Prod.mk.injEq, Sum.inl.injEq, Sum.inr.injEq, reduceCtorEq,
                          decide_eq_true_eq, decide_eq_false_iff_not, Int.toNat_natCast,
                          Bool.not_eq_true', Bool.and_eq_true, Bool.or_eq_true, Bool.false_eq_true,
                          MsSet.length_add, MsSet.contains_foldl_add,
                          List.length_append, List.length_replicate, List.length_map, List.length_range] at *
           all_goals ms_tree_acyclic))
      | grind
    ))

/-- Reduction lemmas for `Except.bind` on known constructors without unfolding `Except.bind`
    inside `runLoop` step lambdas. -/
theorem except_bind_ok {ε α β : Type} (a : α) (f : α → Except ε β) :
    Except.bind (.ok a) f = f a := rfl

theorem except_bind_err {ε α β : Type} (e : ε) (f : α → Except ε β) :
    Except.bind (.error e) f = .error e := rfl

theorem except_bind_assoc {ε α β γ : Type} (x : Except ε α) (f : α → Except ε β) (g : β → Except ε γ) :
    Except.bind (Except.bind x f) g = Except.bind x (fun a => Except.bind (f a) g) := by
  cases x <;> rfl

/-- Iterative depth-first branch-pruning tactic that splits preconditions in O(1) without
    `split` simp blowup, rewrites counted loops via closed-form induction lemmas, and falls back
    to `ms_tree_acyclic` for checked arithmetic. -/
macro "ms_tree_loop" : tactic =>
  `(tactic| (
      repeat (
        first
        | (with_reducible rfl)
        | (exact True.intro)
        | assumption
        | (symm; assumption)
        | contradiction
        | omega
        | (with_reducible apply ite_prop_of_split <;> intro)
        | (with_reducible apply ite_eq_of_split <;> intro)
        | (with_reducible apply ite_bind_eq_of_split <;> (
             intro;
             try simp only [except_bind_assoc, except_bind_ok, except_bind_err, msCall_ok,
                            msCall_error_require, msCall_error_callee, msCall_error_bind,
                            Except.error.injEq, reduceCtorEq]))
        | (with_reducible apply lawOk_ite_of_split <;> (
             intro;
             try simp only [lawOk_ok, lawOk_error, msCall_ok, msCall_error_require,
                            msCall_error_callee, Except.error.injEq, reduceCtorEq]))
        | (with_reducible apply except_isOk_ite_of_split <;> (
             intro;
             try simp only [Except.isOk, Except.toBool, msCall_ok, msCall_isOk]))
        | (with_reducible apply app2_ite_of_split <;> (
             intro;
             try simp only [msCall_ok, msCall_error_require, msCall_error_callee]))
        | (with_reducible apply app2_ite_bind_of_split <;> (
             intro;
             try simp only [except_bind_assoc, except_bind_ok, except_bind_err, msCall_ok,
                            msCall_error_require, msCall_error_callee, msCall_error_bind]))
        | (ms_chk_step;
           try simp only [except_bind_assoc, except_bind_ok, except_bind_err, lawOk_ite, lawOk_ok, lawOk_error,
                          msCall_ok, msCall_error_require, msCall_error_callee,
                          msCall_error_bind, msCall_isOk, msCall_error_ne_ok, msCall_ite, msCall_bind,
                          Except.isOk, Except.toBool, Except.error.injEq, Except.ok.injEq,
                          reduceCtorEq] at *)
        | (ms_loop_rw <;>
             first
             | ms_loop_side
             | (try simp only [except_bind_assoc, except_bind_ok, except_bind_err, lawOk_ite, lawOk_ok, lawOk_error,
                               msCall_ok, msCall_error_require, msCall_error_callee,
                               msCall_error_bind, msCall_isOk, msCall_error_ne_ok, msCall_ite, msCall_bind,
                               Except.isOk, Except.toBool, Except.error.injEq, Except.ok.injEq,
                               Sum.inl.injEq, Sum.inr.injEq, reduceCtorEq,
                               List.length_append, List.length_replicate, List.nil_append,
                               MsSet.contains_foldl_add] at *))
        | (rw [runLoopBreak_list_contains] at * <;>
             first
             | ms_loop_side
             | (try simp only [except_bind_assoc, except_bind_ite, except_bind_ok, except_bind_err,
                               msCall_ok, msCall_error_require, msCall_error_callee,
                               msCall_error_bind, msCall_isOk, msCall_error_ne_ok, msCall_ite, msCall_bind,
                               Except.isOk, Except.toBool,
                               Except.error.injEq, Except.ok.injEq, Sum.inl.injEq, Sum.inr.injEq, reduceCtorEq] at *))
        | (split at * <;> (
             try simp only [except_bind_assoc, except_bind_ok, except_bind_err, lawOk_ite, lawOk_ok, lawOk_error,
                            msCall_ok, msCall_error_require, msCall_error_callee,
                            msCall_error_bind, msCall_isOk, msCall_error_ne_ok, msCall_ite, msCall_bind,
                            Except.isOk, Except.toBool, Except.error.injEq, Except.ok.injEq,
                            Prod.mk.injEq, Sum.inl.injEq, Sum.inr.injEq, reduceCtorEq,
                            decide_eq_true_eq, decide_eq_false_iff_not, Int.toNat_natCast,
                            Bool.not_eq_true', Bool.and_eq_true, Bool.or_eq_true, Bool.false_eq_true,
                            MsSet.length_add, MsSet.contains_foldl_add,
                            List.length_append, List.length_replicate, List.length_map, List.length_range] at *))
        | (grind (branches := 1))
        | (focus (try simp only [MirTyKind.inRange, chkAdd, chkSub, chkMul, chkDiv, chkRem, chkNarrow, chkBounds,
                          inRangeBool_eq_true, MirTyKind.intMin, MirTyKind.intMax, MirTyKind.isSignedInt,
                          evalChk, evalBin, evalBinScalar, evalCmp, evalCmpScalar, evalUnary, evalSelect,
                          Val.asIntVal?, Val.asBool?, Env.get, Env.set, Env.setMany, Env.empty,
                          RuntimeTrust.combine, Except.isOk, Except.toBool, bind,
                          except_bind_assoc, except_bind_ite, except_bind_ok, except_bind_err, pure, Except.pure,
                          lawOk_ite, lawOk_ok, lawOk_error,
                          msCall_ok, msCall_error_require, msCall_error_callee,
                          msCall_error_bind, msCall_isOk, msCall_error_ne_ok, msCall_ite, msCall_bind,
                          Except.error.injEq, Except.ok.injEq, Prod.mk.injEq, Sum.inl.injEq, Sum.inr.injEq, reduceCtorEq,
                          decide_eq_true_eq, decide_eq_false_iff_not, Int.toNat_natCast,
                          Bool.and_eq_true, Bool.or_eq_true, Bool.not_eq_true',
                          Bool.true_or, Bool.or_true, Bool.false_or, Bool.or_false,
                          Bool.true_and, Bool.and_true, Bool.false_and, Bool.and_false,
                          Bool.not_true, Bool.not_false, Bool.false_eq_true, beq_self_eq_true,
                          List.find?, List.zip, List.map, List.foldl, List.length_append,
                          List.length_cons, List.length_nil, List.length_set, List.length_reverse,
                          List.length_replicate, List.length_map, List.length_range, List.nil_append,
                          List.isEmpty_iff, List.contains_append, List.contains_cons, List.contains_nil,
                          MsSet.contains_empty, MsSet.contains_add, MsSet.contains_add_self,
                          MsSet.contains_remove, MsSet.contains_remove_self, MsSet.contains_foldl_add,
                          MsSet.length_empty, MsSet.length_add, MsSet.isEmpty_empty, MsSet.isEmpty_iff_length_zero,
                          MsMap.contains_empty, MsMap.contains_add, MsMap.contains_add_self,
                          MsMap.contains_addDefault, MsMap.contains_remove, MsMap.contains_remove_self,
                          MsMap.get?_empty, MsMap.get?_add, MsMap.get?_add_self, MsMap.get?_addDefault,
                          MsMap.get?_remove, MsMap.get?_remove_self,
                          MsMap.length_empty, MsMap.length_add_empty, MsMap.length_addDefault_empty,
                          MsMap.isEmpty_empty, MsMap.isEmpty_iff_length_zero,
                          beq_iff_eq] at *;
                  ms_tree_acyclic))
      )
    ))

/-- Automated Manuscript verification tactic: discharges acyclic/branching goals, counted loops
    via closed-form induction, collection algebra, checked arithmetic, and congruence. -/
macro "ms_prove" : tactic =>
  `(tactic| (
    first
    | (try simp only [bind, pure, Except.pure, except_bind_assoc, except_bind_ok, except_bind_err, Except.isOk, Except.toBool,
                      lawOk_ite, lawOk_ok, lawOk_error,
                      msCall_ok, msCall_error_require, msCall_error_callee,
                      msCall_error_bind, msCall_isOk, msCall_error_ne_ok, msCall_ite, msCall_bind,
                      Except.error.injEq, Except.ok.injEq, Prod.mk.injEq, Sum.inl.injEq, Sum.inr.injEq, reduceCtorEq,
                      MirTyKind.inRange, inRangeBool_eq_true, MirTyKind.intMin, MirTyKind.intMax, MirTyKind.isSignedInt,
                      decide_eq_true_eq, decide_eq_false_iff_not, Int.toNat_natCast,
                      Bool.and_eq_true, Bool.or_eq_true, Bool.not_eq_true',
                      Bool.true_or, Bool.or_true, Bool.false_or, Bool.or_false,
                      Bool.true_and, Bool.and_true, Bool.false_and, Bool.and_false,
                      Bool.not_true, Bool.not_false, Bool.false_eq_true, beq_self_eq_true,
                      List.length_append, List.length_cons, List.length_nil,
                      List.length_set, List.length_reverse, List.length_replicate,
                      List.length_map, List.length_range, List.nil_append,
                      MsSet.contains_empty, MsSet.contains_add, MsSet.contains_add_self,
                      MsSet.contains_remove, MsSet.contains_remove_self, MsSet.contains_foldl_add,
                      MsSet.length_empty, MsSet.isEmpty_empty, MsSet.isEmpty_iff_length_zero,
                      MsMap.contains_empty, MsMap.contains_add, MsMap.contains_add_self,
                      MsMap.contains_addDefault, MsMap.contains_remove, MsMap.contains_remove_self,
                      MsMap.get?_empty, MsMap.get?_add, MsMap.get?_add_self, MsMap.get?_addDefault,
                      MsMap.get?_remove, MsMap.get?_remove_self,
                      MsMap.length_empty, MsMap.length_add_empty, MsMap.length_addDefault_empty,
                      MsMap.isEmpty_empty, MsMap.isEmpty_iff_length_zero] at *
       first | (grind (branches := 2)) | (all_goals (ms_tree_loop; done)))
    | (try simp only [MirTyKind.inRange, chkAdd, chkSub, chkMul, chkDiv, chkRem, chkNarrow, chkBounds,
                      inRangeBool_eq_true, MirTyKind.intMin, MirTyKind.intMax, MirTyKind.isSignedInt,
                      evalChk, evalBin, evalBinScalar, evalCmp, evalCmpScalar, evalUnary, evalSelect,
                      Val.asIntVal?, Val.asBool?, Env.get, Env.set, Env.setMany, Env.empty,
                      RuntimeTrust.combine, Except.isOk, Except.toBool, bind,
                      except_bind_assoc, except_bind_ite, except_bind_ok, except_bind_err, pure, Except.pure,
                      lawOk_ite, lawOk_ok, lawOk_error,
                      msCall_ok, msCall_error_require, msCall_error_callee,
                      msCall_error_bind, msCall_isOk, msCall_error_ne_ok, msCall_ite, msCall_bind,
                      Except.error.injEq, Except.ok.injEq, Prod.mk.injEq, Sum.inl.injEq, Sum.inr.injEq, reduceCtorEq,
                      decide_eq_true_eq, decide_eq_false_iff_not, Int.toNat_natCast,
                      Bool.and_eq_true, Bool.or_eq_true, Bool.not_eq_true',
                      Bool.true_or, Bool.or_true, Bool.false_or, Bool.or_false,
                      Bool.true_and, Bool.and_true, Bool.false_and, Bool.and_false,
                      Bool.not_true, Bool.not_false, Bool.false_eq_true, beq_self_eq_true,
                      List.find?, List.zip, List.map, List.foldl, List.length_append,
                      List.length_cons, List.length_nil, List.length_set, List.length_reverse,
                      List.length_replicate, List.length_map, List.length_range, List.nil_append,
                      List.isEmpty_iff, List.contains_append, List.contains_cons, List.contains_nil,
                      MsSet.contains_empty, MsSet.contains_add, MsSet.contains_add_self,
                      MsSet.contains_remove, MsSet.contains_remove_self, MsSet.contains_foldl_add,
                      MsSet.length_empty, MsSet.length_add, MsSet.isEmpty_empty, MsSet.isEmpty_iff_length_zero,
                      MsMap.contains_empty, MsMap.contains_add, MsMap.contains_add_self,
                      MsMap.contains_addDefault, MsMap.contains_remove, MsMap.contains_remove_self,
                      MsMap.get?_empty, MsMap.get?_add, MsMap.get?_add_self, MsMap.get?_addDefault,
                      MsMap.get?_remove, MsMap.get?_remove_self,
                      MsMap.length_empty, MsMap.length_add_empty, MsMap.length_addDefault_empty,
                      MsMap.isEmpty_empty, MsMap.isEmpty_iff_length_zero,
                      beq_iff_eq] at *
       all_goals ms_tree_acyclic)
    | omega
    | grind
  ))

/-- Tactic for proving MIR operational evaluation goals (`CallFaultFree`, `SatisfiesSpec`)
    with explicit fuel supply. -/
macro "ms_prove_mir" fuel:num : tactic =>
  `(tactic| (
    refine ⟨$fuel, ?_, ?_, ?_, ?_⟩
    <;> first | rfl | ms_prove
  ))

end Manuscript
