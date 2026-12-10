import Prelude
import Gen
open Ms

def Sorted (xs : Array Int) : Prop := ∀ i j, i ≤ j → j < xs.size → xs[i]! ≤ xs[j]!

/-- The invariant for the machine-exported block functions (one loop trip = 6 block steps). -/
theorem gen_inv (xs : Array Int) (v : Int) (hs : Sorted xs) (hn : xs.size < 2 ^ 63) :
    ∀ k lo hi, hi - lo = k → lo ≤ hi → hi ≤ xs.size →
      (∀ i, i < lo → xs[i]! < v) → (∀ i, hi ≤ i → i < xs.size → v ≤ xs[i]!) →
      ∀ n, 7 * k + 7 ≤ n →
      ∃ r, find_b1 n xs v lo hi = some (.ok r) ∧ lo ≤ r ∧ r ≤ hi ∧
        (∀ i, i < r → xs[i]! < v) ∧ (∀ i, r ≤ i → i < xs.size → v ≤ xs[i]!) := by
  intro k
  induction k using Nat.strongRecOn with
  | _ k ih =>
    intro lo hi hk hlh hhs hlo hhi n hn7
    obtain ⟨m, rfl⟩ : ∃ m, n = m + 7 := ⟨n - 7, by omega⟩
    by_cases hlt : lo < hi
    · have hd : usubW hi lo = hi - lo := by unfold usubW U64; omega
      have hmid : lo + (hi - lo) / 2 < xs.size := by omega
      have hsmall : lo + (hi - lo) / 2 < 2 ^ 63 := by omega
      have hadd1 : lo + (hi - lo) / 2 + 1 < U64 := by unfold U64; omega
      have h1 : udivChk (hi - lo) 2 = some (.ok ((hi - lo) / 2)) := udivChk_ok (by omega)
      have h2 : uaddChk lo ((hi - lo) / 2) = some (.ok (lo + (hi - lo) / 2)) := uaddChk_ok (by unfold U64; omega)
      have h3 : listGet xs ((lo + (hi - lo) / 2 : Nat) : Int) = some (.ok xs[lo + (hi - lo) / 2]) := listGet_ok hmid
      have h5 : xs[lo + (hi - lo) / 2]! = xs[lo + (hi - lo) / 2] := by simp [hmid]
      rw [find_b1]
      simp only [find_b2, find_b3, find_b4, find_b5, Bind.bind, bind', hlt, decide_true, ite_true, hd, h1, h2,
        u2i_small hsmall, h3]
      by_cases hx : xs[lo + (hi - lo) / 2] < v
      · simp only [hx, decide_true, ite_true, find_b6, Bind.bind, bind', uaddChk_ok hadd1]
        obtain ⟨r, hr, a, b, c, d⟩ := ih (hi - (lo + (hi - lo) / 2 + 1)) (by omega) (lo + (hi - lo) / 2 + 1) hi rfl
          (by omega) hhs
          (fun i hi' => by
            by_cases e : i < lo + (hi - lo) / 2
            · have := hs i (lo + (hi - lo) / 2) (by omega) hmid
              omega
            · have : i = lo + (hi - lo) / 2 := by omega
              subst this; omega) hhi (m + 1) (by omega)
        exact ⟨r, hr, by omega, b, c, d⟩
      · simp only [hx, decide_false, Bool.false_eq_true, ite_false]
        obtain ⟨r, hr, a, b, c, d⟩ := ih (lo + (hi - lo) / 2 - lo) (by omega) lo (lo + (hi - lo) / 2) rfl (by omega) (by omega) hlo
          (fun i hi' hi2 => by
            by_cases e : i = lo + (hi - lo) / 2
            · subst e; omega
            · have := hs (lo + (hi - lo) / 2) i (by omega) hi2
              omega) (m + 2) (by omega)
        exact ⟨r, hr, a, by omega, c, d⟩
    · have : lo = hi := by omega
      subst this
      simp [find_b1, find_b8, hlt, Bind.bind, bind', pure, Pure.pure, pure']
      exact ⟨hlo, hhi⟩

theorem gen_spec (xs : Array Int) (v : Int) (hs : Sorted xs) (hn : xs.size < 2 ^ 63) :
    ∃ fuel r, find_b0 fuel xs v = some (.ok r) ∧ r ≤ xs.size ∧
      (∀ i, i < r → xs[i]! < v) ∧ (∀ i, r ≤ i → i < xs.size → v ≤ xs[i]!) := by
  have hi2u : i2u (listLen xs) = xs.size := by
    simp [i2u, listLen, U64]; omega
  obtain ⟨r, hr, _, b, c, d⟩ := gen_inv xs v hs hn xs.size 0 xs.size (by omega) (by omega) (by omega)
    (fun i h => by omega) (fun i h1 h2 => by omega) (7 * xs.size + 7) (by omega)
  refine ⟨7 * xs.size + 8, r, ?_, b, c, d⟩
  simp only [find_b0, Bind.bind, bind', hi2u]
  exact hr

#print axioms gen_spec
