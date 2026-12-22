/-
  Manuscript.Loop: General well-founded loop induction, ranking functions, and automatic
  counted-loop invariant theorems for verifying unbounded loops in Manuscript MIR.
-/
import Manuscript.Exec

namespace Manuscript

private theorem repeat_succ_left {α : Type} (f : α → α) (n : Nat) (x : α) :
    Nat.repeat f (n + 1) x = Nat.repeat f n (f x) := by
  induction n with
  | zero => rfl
  | succ m ih => exact congrArg f ih

/-- General Hoare-style loop induction with an invariant `Inv` and a `Nat` ranking function `measure`.
    If `Inv s` holds initially, and whenever `cond s = true` and `Inv s` holds the step body
    preserves `Inv` and strictly decreases `measure`, then the loop terminates in a state
    satisfying `Inv s ∧ cond s = false`. -/
theorem loop_while_ind {State : Type}
    (Inv : State → Prop)
    (measure : State → Nat)
    (cond : State → Bool)
    (step : State → State)
    (hStep : ∀ s, Inv s → cond s = true → Inv (step s) ∧ measure (step s) < measure s) :
    ∀ (k : Nat) (s : State), Inv s → measure s ≤ k →
      ∃ n s', Nat.repeat step n s = s' ∧ Inv s' ∧ cond s' = false := by
  intro k
  induction k with
  | zero =>
    intro s hInv hLe
    cases hCond : cond s with
    | false =>
      exact ⟨0, s, rfl, hInv, hCond⟩
    | true =>
      have ⟨_, hLt⟩ := hStep s hInv hCond
      omega
  | succ k ih =>
    intro s hInv hLe
    cases hCond : cond s with
    | false =>
      exact ⟨0, s, rfl, hInv, hCond⟩
    | true =>
      have ⟨hInv', hLt⟩ := hStep s hInv hCond
      have hLe' : measure (step s) ≤ k := by omega
      obtain ⟨n, s', hRep, hInvFinal, hCondFinal⟩ := ih (step s) hInv' hLe'
      exact ⟨n + 1, s', by rw [repeat_succ_left, hRep], hInvFinal, hCondFinal⟩

/-- Fault-aware loop induction: proves both termination AND absence of faults (`Except.ok`)
    on every iteration using an invariant `Inv` and ranking function `measure`. -/
def runLoop {State : Type} (cond : State → Bool) (step : State → Except String State) :
    Nat → State → Except String State
  | 0, _ => .error "out of fuel"
  | fuel + 1, s =>
    if cond s then
      match step s with
      | .ok s' => runLoop cond step fuel s'
      | .error e => .error e
    else .ok s

theorem runLoop_ind {State : Type}
    (Inv : State → Prop)
    (measure : State → Nat)
    (cond : State → Bool)
    (step : State → Except String State)
    (hStep : ∀ s, Inv s → cond s = true →
      ∃ s', step s = .ok s' ∧ Inv s' ∧ measure s' < measure s) :
    ∀ (k : Nat) (s : State), Inv s → measure s ≤ k →
      ∃ s', runLoop cond step (k + 1) s = .ok s' ∧ Inv s' ∧ cond s' = false := by
  intro k
  induction k with
  | zero =>
    intro s hInv hLe
    cases hCond : cond s with
    | false =>
      exact ⟨s, by simp [runLoop, hCond], hInv, hCond⟩
    | true =>
      obtain ⟨s', _, _, hLt⟩ := hStep s hInv hCond
      omega
  | succ k ih =>
    intro s hInv hLe
    cases hCond : cond s with
    | false =>
      exact ⟨s, by simp [runLoop, hCond], hInv, hCond⟩
    | true =>
      obtain ⟨s', hEq, hInv', hLt⟩ := hStep s hInv hCond
      have hLe' : measure s' ≤ k := by omega
      obtain ⟨sFinal, hRun, hInvFinal, hCondFinal⟩ := ih s' hInv' hLe'
      refine ⟨sFinal, ?_, hInvFinal, hCondFinal⟩
      simp only [runLoop, hCond, ↓reduceIte, hEq]
      exact hRun

/-- Automatic counted ascending loop theorem (`for i in 0..n` / `while i < n` with step 1):
    automatically supplies the ranking function `n - i` and loop-index bounds `0 ≤ i ∧ i ≤ n`. -/
theorem counted_up_fault_free {Acc : Type}
    (n : Int) (hn : 0 ≤ n)
    (Inv : Int → Acc → Prop)
    (body : Int → Acc → Except String Acc)
    (acc0 : Acc)
    (hInit : Inv 0 acc0)
    (hBody : ∀ i acc, 0 ≤ i → i < n → Inv i acc →
      ∃ acc', body i acc = .ok acc' ∧ Inv (i + 1) acc') :
    ∃ accFinal,
      runLoop (fun (p : Int × Acc) => decide (p.1 < n))
              (fun (p : Int × Acc) => (body p.1 p.2).map (fun a' => (p.1 + 1, a')))
              (n.toNat + 1) (0, acc0) = .ok (n, accFinal) ∧
      Inv n accFinal := by
  let FullInv : Int × Acc → Prop := fun p => 0 ≤ p.1 ∧ p.1 ≤ n ∧ Inv p.1 p.2
  let meas : Int × Acc → Nat := fun p => (n - p.1).toNat
  have hStep : ∀ s, FullInv s → decide (s.1 < n) = true →
      ∃ s', ((body s.1 s.2).map (fun a' => (s.1 + 1, a'))) = .ok s' ∧
            FullInv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨hi0, hin, hInv⟩ hCond
    have hlt : i < n := of_decide_eq_true hCond
    obtain ⟨acc', hEq, hInv'⟩ := hBody i acc hi0 hlt hInv
    refine ⟨(i + 1, acc'), ?_, ⟨by omega, by omega, hInv'⟩, ?_⟩
    · simp [Except.map, hEq]
    · dsimp [meas]; omega
  obtain ⟨⟨iFinal, accFinal⟩, hRun, ⟨hi0, hin, hInvFinal⟩, hNotCond⟩ :=
    runLoop_ind FullInv meas _ _ hStep n.toNat (0, acc0) ⟨by omega, hn, hInit⟩ (by dsimp [meas]; omega)
  have hEqN : iFinal = n := by
    have hge : ¬ (iFinal < n) := of_decide_eq_false hNotCond
    omega
  subst hEqN
  exact ⟨accFinal, hRun, hInvFinal⟩

/-- Automatic counted descending loop theorem (`while i > 0` with step -1):
    automatically supplies ranking function `i.toNat` and bounds `0 ≤ i ≤ start`. -/
theorem counted_down_fault_free {Acc : Type}
    (start : Int) (hStart : 0 ≤ start)
    (Inv : Int → Acc → Prop)
    (body : Int → Acc → Except String Acc)
    (acc0 : Acc)
    (hInit : Inv start acc0)
    (hBody : ∀ i acc, 0 < i → i ≤ start → Inv i acc →
      ∃ acc', body i acc = .ok acc' ∧ Inv (i - 1) acc') :
    ∃ accFinal,
      runLoop (fun (p : Int × Acc) => decide (0 < p.1))
              (fun (p : Int × Acc) => (body p.1 p.2).map (fun a' => (p.1 - 1, a')))
              (start.toNat + 1) (start, acc0) = .ok (0, accFinal) ∧
      Inv 0 accFinal := by
  let FullInv : Int × Acc → Prop := fun p => 0 ≤ p.1 ∧ p.1 ≤ start ∧ Inv p.1 p.2
  let meas : Int × Acc → Nat := fun p => p.1.toNat
  have hStep : ∀ s, FullInv s → decide (0 < s.1) = true →
      ∃ s', ((body s.1 s.2).map (fun a' => (s.1 - 1, a'))) = .ok s' ∧
            FullInv s' ∧ meas s' < meas s := by
    intro ⟨i, acc⟩ ⟨hi0, his, hInv⟩ hCond
    have hgt : 0 < i := of_decide_eq_true hCond
    obtain ⟨acc', hEq, hInv'⟩ := hBody i acc hgt his hInv
    refine ⟨(i - 1, acc'), ?_, ⟨by omega, by omega, hInv'⟩, ?_⟩
    · simp [Except.map, hEq]
    · dsimp [meas]; omega
  obtain ⟨⟨iFinal, accFinal⟩, hRun, ⟨hi0, _, hInvFinal⟩, hNotCond⟩ :=
    runLoop_ind FullInv meas _ _ hStep start.toNat (start, acc0) ⟨hStart, Int.le_refl _, hInit⟩ (by dsimp [meas]; omega)
  have hEq0 : iFinal = 0 := by
    have hle : ¬ (0 < iFinal) := of_decide_eq_false hNotCond
    omega
  subst hEq0
  exact ⟨accFinal, hRun, hInvFinal⟩

/-- Automatic list-traversal loop theorem (`for x in xs`):
    proves fault-free iteration over an arbitrary list of length `xs.length` without unrolling bounds. -/
theorem list_loop_fault_free {α Acc : Type}
    (xs : List α)
    (Inv : Nat → Acc → Prop)
    (body : Nat → α → Acc → Except String Acc)
    (acc0 : Acc)
    (hInit : Inv 0 acc0)
    (hBody : ∀ i (h : i < xs.length) acc, Inv i acc →
      ∃ acc', body i (xs[i]'h) acc = .ok acc' ∧ Inv (i + 1) acc') :
    ∃ accFinal, Inv xs.length accFinal := by
  have go : ∀ k, k ≤ xs.length → ∃ acc, Inv k acc := by
    intro k
    induction k with
    | zero => intro _; exact ⟨acc0, hInit⟩
    | succ k ih =>
      intro hle
      obtain ⟨acc, hInv⟩ := ih (by omega)
      have hlt : k < xs.length := by omega
      obtain ⟨acc', _, hInv'⟩ := hBody k hlt acc hInv
      exact ⟨acc', hInv'⟩
  exact go xs.length (Nat.le_refl _)

/-- Fault-aware loop combinator with early return (`Sum.inl ret` exits the loop immediately,
    `Sum.inr nextState` continues to the next iteration). -/
def runLoopBreak {State Ret : Type}
    (cond : State → Bool) (step : State → Except String (Sum Ret State)) :
    Nat → State → Except String (Sum Ret State)
  | 0, _ => .error "out of fuel"
  | fuel + 1, s =>
    if cond s then
      match step s with
      | .ok (.inl r) => .ok (.inl r)
      | .ok (.inr s') => runLoopBreak cond step fuel s'
      | .error e => .error e
    else .ok (.inr s)

/-- General induction principle for early-exit loops (`runLoopBreak`):
    proves fault-freedom and either an early return satisfying `PostRet`, or normal loop
    termination satisfying `Inv s' ∧ cond s' = false`. -/
theorem runLoopBreak_ind {State Ret : Type}
    (Inv : State → Prop)
    (PostRet : Ret → Prop)
    (measure : State → Nat)
    (cond : State → Bool)
    (step : State → Except String (Sum Ret State))
    (hStep : ∀ s, Inv s → cond s = true →
      (∃ r, step s = .ok (.inl r) ∧ PostRet r) ∨
      (∃ s', step s = .ok (.inr s') ∧ Inv s' ∧ measure s' < measure s)) :
    ∀ (k : Nat) (s : State), Inv s → measure s ≤ k →
      (∃ r, runLoopBreak cond step (k + 1) s = .ok (.inl r) ∧ PostRet r) ∨
      (∃ s', runLoopBreak cond step (k + 1) s = .ok (.inr s') ∧ Inv s' ∧ cond s' = false) := by
  intro k
  induction k with
  | zero =>
    intro s hInv hLe
    cases hCond : cond s with
    | false =>
      exact Or.inr ⟨s, by simp [runLoopBreak, hCond], hInv, hCond⟩
    | true =>
      rcases hStep s hInv hCond with ⟨r, hEq, hPost⟩ | ⟨s', _, _, hLt⟩
      · exact Or.inl ⟨r, by simp [runLoopBreak, hCond, hEq], hPost⟩
      · omega
  | succ k ih =>
    intro s hInv hLe
    cases hCond : cond s with
    | false =>
      exact Or.inr ⟨s, by simp [runLoopBreak, hCond], hInv, hCond⟩
    | true =>
      rcases hStep s hInv hCond with ⟨r, hEq, hPost⟩ | ⟨s', hEq, hInv', hLt⟩
      · exact Or.inl ⟨r, by simp [runLoopBreak, hCond, hEq], hPost⟩
      · have hLe' : measure s' ≤ k := by omega
        rcases ih s' hInv' hLe' with ⟨r, hRun, hPost⟩ | ⟨sFin, hRun, hInvFin, hCondFin⟩
        · exact Or.inl ⟨r, by simp only [runLoopBreak, hCond, ↓reduceIte, hEq]; exact hRun, hPost⟩
        · exact Or.inr ⟨sFin, by simp only [runLoopBreak, hCond, ↓reduceIte, hEq]; exact hRun, hInvFin, hCondFin⟩

end Manuscript
