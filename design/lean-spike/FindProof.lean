import Prelude
import Find
open Ms

def Sorted (xs : Array Int) : Prop := ∀ i j, i ≤ j → j < xs.size → xs[i]! ≤ xs[j]!

theorem find_b1_inv (xs : Array Int) (v : Int) (hs : Sorted xs) (hn : xs.size < 2 ^ 63) :
    ∀ fuel lo hi, lo ≤ hi → hi ≤ xs.size → hi - lo < fuel →
      (∀ i, i < lo → xs[i]! < v) → (∀ i, hi ≤ i → i < xs.size → v ≤ xs[i]!) →
      ∃ r, find_b1 xs v fuel lo hi = some (.ok r) ∧ lo ≤ r ∧ r ≤ hi ∧
        (∀ i, i < r → xs[i]! < v) ∧ (∀ i, r ≤ i → i < xs.size → v ≤ xs[i]!) := by
  intro fuel
  induction fuel with
  | zero => intro lo hi _ _ h; omega
  | succ n ih =>
    intro lo hi hlh hhs hf hlo hhi
    by_cases hlt : lo < hi
    · have hd : usubW hi lo = hi - lo := by unfold usubW U64; omega
      have hdiv : (hi - lo) / 2 + lo < hi := by omega
      have hmid : lo + (hi - lo) / 2 < xs.size := by omega
      have hU : lo + (hi - lo) / 2 < U64 := by unfold U64; omega
      have hsmall : lo + (hi - lo) / 2 < 2 ^ 63 := by omega
      have hadd1 : lo + (hi - lo) / 2 + 1 < U64 := by unfold U64; omega
      have h1 : udivChk (hi - lo) 2 = some (.ok ((hi - lo) / 2)) := udivChk_ok (by omega)
      have h2 : uaddChk lo ((hi - lo) / 2) = some (.ok (lo + (hi - lo) / 2)) := uaddChk_ok (by unfold U64; omega)
      have h3 := listGet_ok (xs := xs) hmid
      unfold find_b1
      simp only [hlt, ↓reduceIte, hd]
      have h3' : listGet xs ((lo + (hi - lo) / 2 : Nat) : Int) = some (.ok xs[lo + (hi - lo) / 2]) := h3
      simp only [Bind.bind, bind', h1, h2, u2i_small hsmall, h3']
      have h5 : xs[lo + (hi - lo) / 2]! = xs[lo + (hi - lo) / 2] := by simp [getElem!_def, hmid]
      by_cases hx : xs[lo + (hi - lo) / 2] < v
      · simp only [hx, ↓reduceIte]
        rw [uaddChk_ok hadd1]
        obtain ⟨r, hr, a, b, c, d⟩ := ih (lo + (hi - lo) / 2 + 1) hi (by omega) hhs (by omega)
          (fun i hi' => by
            by_cases e : i < lo + (hi - lo) / 2
            · have := hs i (lo + (hi - lo) / 2) (by omega) hmid
              omega
            · have : i = lo + (hi - lo) / 2 := by omega
              subst this; omega) hhi
        exact ⟨r, hr, by omega, b, c, d⟩
      · simp only [hx, ↓reduceIte]
        obtain ⟨r, hr, a, b, c, d⟩ := ih lo (lo + (hi - lo) / 2) (by omega) (by omega) (by omega) hlo
          (fun i hi' hi2 => by
            by_cases e : i = lo + (hi - lo) / 2
            · subst e; omega
            · have := hs (lo + (hi - lo) / 2) i (by omega) hi2
              omega)
        exact ⟨r, hr, a, by omega, c, d⟩
    · have : lo = hi := by omega
      subst this
      unfold find_b1
      simp [hlt, pure, Pure.pure, pure']
      exact ⟨hlo, hhi⟩

/-- Final statement: for every sorted list shorter than 2^63 (a list cannot be larger),
`find` never faults, terminates, and returns the insertion point. -/
theorem find_spec (xs : Array Int) (v : Int) (hs : Sorted xs) (hn : xs.size < 2 ^ 63) :
    ∃ fuel r, find xs v fuel = some (.ok r) ∧ r ≤ xs.size ∧
      (∀ i, i < r → xs[i]! < v) ∧ (∀ i, r ≤ i → i < xs.size → v ≤ xs[i]!) := by
  obtain ⟨r, hr, _, b, c, d⟩ := find_b1_inv xs v hs hn (xs.size + 1) 0 xs.size (by omega) (by omega)
    (by omega) (fun i h => by omega) (fun i h1 h2 => by omega)
  exact ⟨xs.size + 1, r, hr, b, c, d⟩

#print axioms find_spec
