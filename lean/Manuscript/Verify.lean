/-
  Manuscript.Verify: Verification predicates, specification combinators, reporting types,
  and automated proof tactics (`ms_prove`, `ms_mir_simp`) for Manuscript Lean verification.
-/
import Manuscript.Loop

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

/-- Recursive branch-pruning tactic for acyclic/branching goals after checked-op unfolding. -/
syntax "ms_tree_acyclic" : tactic
macro_rules
  | `(tactic| ms_tree_acyclic) => `(tactic| (
      first
      | rfl
      | trivial
      | assumption
      | (symm; assumption)
      | contradiction
      | omega
      | (split at * <;> (
           try simp only [Except.isOk, Except.toBool, Except.error.injEq, Except.ok.injEq,
                          reduceCtorEq, decide_eq_true_eq, decide_eq_false_iff_not,
                          Bool.not_eq_true', Bool.and_eq_true, Bool.or_eq_true] at *
           all_goals ms_tree_acyclic))
      | grind
    ))

/-- Recursive branch-pruning tactic that splits preconditions first, then rewrites counted loops
    via `runLoop_counted_up_linear` before falling back to `ms_tree_acyclic` for checked arithmetic. -/
syntax "ms_tree_loop" : tactic
macro_rules
  | `(tactic| ms_tree_loop) => `(tactic| (
      first
      | rfl
      | trivial
      | assumption
      | (symm; assumption)
      | contradiction
      | omega
      | (split at * <;> (
           try simp only [Except.isOk, Except.toBool, Except.error.injEq, Except.ok.injEq,
                          reduceCtorEq, decide_eq_true_eq, decide_eq_false_iff_not,
                          Bool.not_eq_true', Bool.and_eq_true, Bool.or_eq_true] at *
           all_goals ms_tree_loop))
      | (rw [runLoop_counted_up_linear] at * <;>
           first
           | omega
           | (simp only [MirTyKind.intMax] <;> omega)
           | (simp only [MirTyKind.inRange, MirTyKind.intMin, MirTyKind.intMax] <;> omega)
           | (try simp only [Except.bind, Except.isOk, Except.toBool,
                             Except.error.injEq, Except.ok.injEq, reduceCtorEq] at *
              all_goals ms_tree_loop))
      | (try simp only [MirTyKind.inRange, MirTyKind.inRangeBool, MirTyKind.intMin, MirTyKind.intMax,
                        chkAdd, chkSub, chkMul, chkDiv, chkRem, chkNarrow, chkBounds,
                        evalChk, evalBin, evalBinScalar, evalCmp, evalCmpScalar, evalUnary, evalSelect,
                        Val.asIntVal?, Val.asBool?, Env.get, Env.set, Env.setMany, Env.empty,
                        RuntimeTrust.combine, Except.isOk, Except.toBool, bind, Except.bind, pure, Except.pure,
                        Except.error.injEq, Except.ok.injEq, reduceCtorEq,
                        decide_eq_true_eq, decide_eq_false_iff_not,
                        Bool.and_eq_true, Bool.or_eq_true, Bool.not_eq_true',
                        List.find?, List.zip, List.map, List.foldl, beq_iff_eq] at *
         all_goals ms_tree_acyclic)
    ))

/-- Automated Manuscript verification tactic: discharges acyclic/branching goals, counted loops
    via closed-form induction (`runLoop_counted_up_linear`), checked arithmetic, and congruence. -/
macro "ms_prove" : tactic =>
  `(tactic| (
    first
    | (try simp only [MirTyKind.inRange, MirTyKind.inRangeBool, MirTyKind.intMin, MirTyKind.intMax,
                      chkAdd, chkSub, chkMul, chkDiv, chkRem, chkNarrow, chkBounds,
                      evalChk, evalBin, evalBinScalar, evalCmp, evalCmpScalar, evalUnary, evalSelect,
                      Val.asIntVal?, Val.asBool?, Env.get, Env.set, Env.setMany, Env.empty,
                      RuntimeTrust.combine, Except.isOk, Except.toBool, bind, Except.bind, pure, Except.pure,
                      Except.error.injEq, Except.ok.injEq, reduceCtorEq,
                      decide_eq_true_eq, decide_eq_false_iff_not,
                      Bool.and_eq_true, Bool.or_eq_true, Bool.not_eq_true',
                      List.find?, List.zip, List.map, List.foldl, beq_iff_eq] at *
       all_goals ms_tree_acyclic)
    | (try simp only [bind, pure, Except.pure, Except.isOk, Except.toBool,
                      Except.error.injEq, Except.ok.injEq, reduceCtorEq,
                      MirTyKind.inRange, MirTyKind.inRangeBool, MirTyKind.intMin, MirTyKind.intMax,
                      decide_eq_true_eq, decide_eq_false_iff_not,
                      Bool.and_eq_true, Bool.or_eq_true, Bool.not_eq_true'] at *
       all_goals ms_tree_loop)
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
