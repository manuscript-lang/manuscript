/-
  Manuscript.Collections: Functional models and algebraic proof libraries for Manuscript's
  built-in collection types (`List[T]`, `Bytes`, `Set[K]`, `Map[K, V]`).
-/
namespace Manuscript

/-! ### `MsSet α`: Functional set model wrapped in a distinct structure so dot-notation never collides with `List` -/

structure MsSet (α : Type) where
  elems : List α
  deriving Repr, DecidableEq

namespace MsSet

def empty {α : Type} : MsSet α := ⟨[]⟩

def contains {α : Type} [BEq α] (s : MsSet α) (k : α) : Bool :=
  List.contains s.elems k

def add {α : Type} [BEq α] (s : MsSet α) (k : α) : MsSet α :=
  if List.contains s.elems k then s else ⟨s.elems ++ [k]⟩

def remove {α : Type} [BEq α] (s : MsSet α) (k : α) : MsSet α :=
  ⟨List.filter (fun x => !(x == k)) s.elems⟩

def length {α : Type} (s : MsSet α) : Int :=
  (List.length s.elems : Int)

def isEmpty {α : Type} (s : MsSet α) : Bool :=
  List.isEmpty s.elems

def clear {α : Type} (_ : MsSet α) : MsSet α := ⟨[]⟩

@[simp] theorem contains_empty {α : Type} [BEq α] (k : α) :
    MsSet.contains (MsSet.empty : MsSet α) k = false := rfl

@[simp, grind =] theorem length_empty {α : Type} :
    MsSet.length (MsSet.empty : MsSet α) = 0 := rfl

@[simp] theorem isEmpty_empty {α : Type} :
    MsSet.isEmpty (MsSet.empty : MsSet α) = true := rfl

@[simp] theorem length_nonneg {α : Type} (s : MsSet α) :
    0 ≤ MsSet.length s := Int.natCast_nonneg (List.length s.elems)

@[simp] theorem contains_add {α : Type} [BEq α] [LawfulBEq α] (s : MsSet α) (k x : α) :
    MsSet.contains (MsSet.add s k) x = (x == k || MsSet.contains s x) := by
  unfold MsSet.add MsSet.contains
  by_cases hk : List.contains s.elems k = true
  · simp only [hk, ↓reduceIte]
    by_cases hxk : x = k
    · subst hxk; simp only [beq_self_eq_true, Bool.true_or]; exact hk
    · simp [beq_false_of_ne hxk]
  · simp only [hk, Bool.false_eq_true, ↓reduceIte, List.contains_append, List.contains_cons,
               List.contains_nil, Bool.or_false]
    by_cases hxk : x = k
    · subst hxk; simp
    · simp [beq_false_of_ne hxk]

@[simp] theorem contains_add_self {α : Type} [BEq α] [LawfulBEq α] (s : MsSet α) (k : α) :
    MsSet.contains (MsSet.add s k) k = true := by
  simp

@[simp] theorem contains_remove {α : Type} [BEq α] [LawfulBEq α] (s : MsSet α) (k x : α) :
    MsSet.contains (MsSet.remove s k) x = (!(x == k) && MsSet.contains s x) := by
  cases s with
  | mk xs =>
    unfold MsSet.remove MsSet.contains
    dsimp only
    induction xs with
    | nil => simp
    | cons hd tl ih =>
      simp only [List.filter_cons, List.contains_cons]
      by_cases hhk : hd = k
      · subst hhk
        simp only [beq_self_eq_true, Bool.not_true, Bool.false_eq_true, ↓reduceIte, ih]
        by_cases hxk : x = hd
        · subst hxk; simp
        · simp [beq_false_of_ne hxk]
      · have hneq : (hd == k) = false := beq_false_of_ne hhk
        simp only [hneq, Bool.not_false, ↓reduceIte, List.contains_cons, ih]
        by_cases hxk : x = k
        · subst hxk
          have hxhd : (x == hd) = false := beq_false_of_ne (Ne.symm hhk)
          simp [hxhd]
        · simp [beq_false_of_ne hxk]

@[simp] theorem contains_remove_self {α : Type} [BEq α] [LawfulBEq α] (s : MsSet α) (k : α) :
    MsSet.contains (MsSet.remove s k) k = false := by
  simp

@[simp] theorem length_add {α : Type} [BEq α] (s : MsSet α) (k : α) :
    MsSet.length (MsSet.add s k) = if MsSet.contains s k then MsSet.length s else MsSet.length s + 1 := by
  unfold MsSet.add MsSet.length MsSet.contains
  by_cases hk : List.contains s.elems k = true
  · simp [hk]
  · simp [hk, List.length_append]

theorem length_add_ge {α : Type} [BEq α] (s : MsSet α) (k : α) :
    MsSet.length s ≤ MsSet.length (MsSet.add s k) := by
  rw [length_add]; split <;> omega

theorem length_add_le {α : Type} [BEq α] (s : MsSet α) (k : α) :
    MsSet.length (MsSet.add s k) ≤ MsSet.length s + 1 := by
  rw [length_add]; split <;> omega

theorem length_remove_le {α : Type} [BEq α] (s : MsSet α) (k : α) :
    MsSet.length (MsSet.remove s k) ≤ MsSet.length s := by
  unfold MsSet.remove MsSet.length
  exact Int.ofNat_le.mpr (List.length_filter_le _ _)

grind_pattern length_nonneg => MsSet.length s
grind_pattern length_add_ge => MsSet.length (MsSet.add s k)
grind_pattern length_add_le => MsSet.length (MsSet.add s k)
grind_pattern length_remove_le => MsSet.length (MsSet.remove s k)

@[simp] theorem isEmpty_iff_length_zero {α : Type} (s : MsSet α) :
    MsSet.isEmpty s = decide (MsSet.length s = 0) := by
  cases s with
  | mk xs =>
    unfold MsSet.isEmpty MsSet.length
    cases xs with
    | nil => rfl
    | cons hd tl =>
      simp only [List.isEmpty_cons, List.length_cons, Bool.false_eq, decide_eq_false_iff_not]
      intro h; cases h

@[simp] theorem contains_foldl_add {α : Type} [BEq α] [LawfulBEq α]
    (s0 : MsSet α) (xs : List α) (x : α) :
    MsSet.contains (xs.foldl MsSet.add s0) x = (MsSet.contains s0 x || xs.contains x) := by
  induction xs generalizing s0 with
  | nil => simp
  | cons hd tl ih =>
    simp only [List.foldl_cons, List.contains_cons, ih, contains_add]
    cases (x == hd) <;> cases MsSet.contains s0 x <;> cases tl.contains x <;> rfl

theorem length_foldl_add_ge {α : Type} [BEq α] (s0 : MsSet α) (xs : List α) :
    MsSet.length s0 ≤ MsSet.length (xs.foldl MsSet.add s0) := by
  induction xs generalizing s0 with
  | nil => exact Int.le_refl _
  | cons hd tl ih =>
    simp only [List.foldl_cons]
    exact Int.le_trans (length_add_ge s0 hd) (ih (MsSet.add s0 hd))

theorem length_foldl_add_le {α : Type} [BEq α] (s0 : MsSet α) (xs : List α) :
    MsSet.length (xs.foldl MsSet.add s0) ≤ MsSet.length s0 + (xs.length : Int) := by
  induction xs generalizing s0 with
  | nil => simp
  | cons hd tl ih =>
    simp only [List.foldl_cons, List.length_cons]
    have h1 := ih (MsSet.add s0 hd)
    have h2 := length_add_le s0 hd
    omega

grind_pattern length_foldl_add_ge => MsSet.length (xs.foldl MsSet.add s0)
grind_pattern length_foldl_add_le => MsSet.length (xs.foldl MsSet.add s0)

def Valid {α : Type} (s : MsSet α) : Prop :=
  s.elems.Nodup

private theorem nodup_filter {α : Type} (p : α → Bool) {xs : List α} (h : xs.Nodup) :
    (xs.filter p).Nodup := by
  induction xs with
  | nil => exact List.nodup_nil
  | cons hd tl ih =>
    rw [List.nodup_cons] at h
    simp only [List.filter_cons]
    cases p hd
    · simp only [Bool.false_eq_true, ↓reduceIte]
      exact ih h.2
    · simp only [↓reduceIte]
      rw [List.nodup_cons]
      exact ⟨fun hm => h.1 (List.mem_filter.mp hm).1, ih h.2⟩

@[simp] theorem valid_empty {α : Type} :
    MsSet.Valid (MsSet.empty : MsSet α) := List.nodup_nil

@[simp] theorem valid_clear {α : Type} (s : MsSet α) :
    MsSet.Valid (MsSet.clear s) := List.nodup_nil

theorem valid_add {α : Type} [BEq α] [LawfulBEq α] {s : MsSet α} (h : MsSet.Valid s) (k : α) :
    MsSet.Valid (MsSet.add s k) := by
  unfold MsSet.Valid MsSet.add at *
  by_cases hk : List.contains s.elems k = true
  · simp only [hk, ↓reduceIte]
    exact h
  · simp only [hk, Bool.false_eq_true, ↓reduceIte]
    have hnotmem : k ∉ s.elems := by
      intro hm
      exact hk (List.contains_iff_mem.mpr hm)
    have hsingle : ([k] : List α).Nodup := List.nodup_cons.mpr ⟨List.not_mem_nil, List.nodup_nil⟩
    exact List.nodup_append.mpr ⟨h, hsingle, fun a ha b hb => by
      simp only [List.mem_singleton] at hb
      subst hb
      intro heq
      subst heq
      exact hnotmem ha⟩

theorem valid_remove {α : Type} [BEq α] {s : MsSet α} (h : MsSet.Valid s) (k : α) :
    MsSet.Valid (MsSet.remove s k) := by
  unfold MsSet.Valid MsSet.remove at *
  exact nodup_filter _ h

private theorem length_filter_ne_of_nodup {α : Type} [BEq α] [LawfulBEq α]
    {xs : List α} (hnd : xs.Nodup) (k : α) :
    (List.filter (fun x => !(x == k)) xs).length =
      if xs.contains k then xs.length - 1 else xs.length := by
  induction xs with
  | nil => simp
  | cons hd tl ih =>
    rw [List.nodup_cons] at hnd
    have htl := ih hnd.2
    simp only [List.filter_cons, List.contains_cons]
    by_cases hhk : hd = k
    · subst hhk
      have hnot : tl.contains hd = false := by
        cases hc : tl.contains hd
        · rfl
        · exact absurd (List.contains_iff_mem.mp hc) hnd.1
      simp only [beq_self_eq_true, Bool.not_true, Bool.false_eq_true, ↓reduceIte, Bool.true_or,
                 List.length_cons, Nat.add_sub_cancel, hnot] at htl ⊢
      exact htl
    · have hne : (hd == k) = false := beq_false_of_ne hhk
      have hne' : (k == hd) = false := beq_false_of_ne (Ne.symm hhk)
      simp only [hne, hne', Bool.not_false, ↓reduceIte, Bool.false_or, List.length_cons]
      cases hc : tl.contains k
      · simp only [hc, Bool.false_eq_true, ↓reduceIte] at htl ⊢
        omega
      · have hpos : 0 < tl.length := List.length_pos_of_mem (List.contains_iff_mem.mp hc)
        simp only [hc, ↓reduceIte] at htl ⊢
        omega

theorem length_remove_of_valid {α : Type} [BEq α] [LawfulBEq α] {s : MsSet α}
    (h : MsSet.Valid s) (k : α) :
    MsSet.length (MsSet.remove s k) =
      if MsSet.contains s k then MsSet.length s - 1 else MsSet.length s := by
  cases s with
  | mk xs =>
    unfold MsSet.Valid at h
    unfold MsSet.remove MsSet.length MsSet.contains
    dsimp only at h ⊢
    rw [length_filter_ne_of_nodup h k]
    cases hc : xs.contains k
    · simp
    · have hpos : 0 < xs.length := List.length_pos_of_mem (List.contains_iff_mem.mp hc)
      simp only [↓reduceIte]
      omega

theorem length_pos_of_contains {α : Type} [BEq α] [LawfulBEq α] {s : MsSet α} {k : α}
    (h : MsSet.contains s k = true) :
    0 < MsSet.length s := by
  cases s with
  | mk xs =>
    unfold MsSet.contains at h
    unfold MsSet.length
    dsimp only at h ⊢
    have hpos : 0 < xs.length := List.length_pos_of_mem (List.contains_iff_mem.mp h)
    omega

grind_pattern valid_add => MsSet.Valid (MsSet.add s k)
grind_pattern valid_remove => MsSet.Valid (MsSet.remove s k)
grind_pattern length_remove_of_valid => MsSet.length (MsSet.remove s k)
grind_pattern length_pos_of_contains => MsSet.contains s k

end MsSet

/-! ### `MsMap α β`: Functional map model wrapped in a distinct structure -/

structure MsMap (α β : Type) where
  entries : List (α × β)
  deriving Repr, DecidableEq

namespace MsMap

def empty {α β : Type} : MsMap α β := ⟨[]⟩

def contains {α β : Type} [BEq α] (m : MsMap α β) (k : α) : Bool :=
  List.any m.entries (fun p => p.1 == k)

def get? {α β : Type} [BEq α] (m : MsMap α β) (k : α) : Option β :=
  (List.find? (fun p => p.1 == k) m.entries).map Prod.snd

def add {α β : Type} [BEq α] (m : MsMap α β) (k : α) (v : β) : MsMap α β :=
  ⟨(k, v) :: List.filter (fun p => !(p.1 == k)) m.entries⟩

def addDefault {α β : Type} [BEq α] (m : MsMap α β) (k : α) (v : β) : MsMap α β :=
  if MsMap.contains m k then m else ⟨(k, v) :: m.entries⟩

def remove {α β : Type} [BEq α] (m : MsMap α β) (k : α) : MsMap α β :=
  ⟨List.filter (fun p => !(p.1 == k)) m.entries⟩

def length {α β : Type} (m : MsMap α β) : Int :=
  (List.length m.entries : Int)

def isEmpty {α β : Type} (m : MsMap α β) : Bool :=
  List.isEmpty m.entries

def clear {α β : Type} (_ : MsMap α β) : MsMap α β := ⟨[]⟩

@[simp] theorem contains_empty {α β : Type} [BEq α] (k : α) :
    MsMap.contains (MsMap.empty : MsMap α β) k = false := rfl

@[simp] theorem get?_empty {α β : Type} [BEq α] (k : α) :
    MsMap.get? (MsMap.empty : MsMap α β) k = none := rfl

@[simp] theorem length_empty {α β : Type} :
    MsMap.length (MsMap.empty : MsMap α β) = 0 := rfl

@[simp] theorem isEmpty_empty {α β : Type} :
    MsMap.isEmpty (MsMap.empty : MsMap α β) = true := rfl

@[simp] theorem length_nonneg {α β : Type} (m : MsMap α β) :
    0 ≤ MsMap.length m := Int.natCast_nonneg (List.length m.entries)

@[simp] theorem contains_remove {α β : Type} [BEq α] [LawfulBEq α] (m : MsMap α β) (k x : α) :
    MsMap.contains (MsMap.remove m k) x = (!(x == k) && MsMap.contains m x) := by
  cases m with
  | mk es =>
    unfold MsMap.remove MsMap.contains
    dsimp only
    induction es with
    | nil => simp
    | cons hd tl ih =>
      simp only [List.filter_cons, List.any_cons]
      by_cases hhk : hd.1 = k
      · simp only [hhk, beq_self_eq_true, Bool.not_true, Bool.false_eq_true, ↓reduceIte, ih]
        by_cases hxk : x = k
        · subst hxk; simp
        · simp [beq_false_of_ne hxk, beq_false_of_ne (Ne.symm hxk)]
      · have hneq : (hd.1 == k) = false := beq_false_of_ne hhk
        simp only [hneq, Bool.not_false, ↓reduceIte, List.any_cons, ih]
        by_cases hxk : x = k
        · subst hxk; simp [hneq]
        · simp [beq_false_of_ne hxk]

@[simp] theorem contains_add {α β : Type} [BEq α] [LawfulBEq α] (m : MsMap α β) (k : α) (v : β) (x : α) :
    MsMap.contains (MsMap.add m k v) x = (x == k || MsMap.contains m x) := by
  have hrm := contains_remove m k x
  unfold MsMap.remove MsMap.contains at hrm
  unfold MsMap.add MsMap.contains
  simp only [List.any_cons, hrm]
  by_cases hxk : x = k
  · subst hxk; simp
  · simp [beq_false_of_ne hxk, beq_false_of_ne (Ne.symm hxk)]

@[simp] theorem contains_add_self {α β : Type} [BEq α] [LawfulBEq α] (m : MsMap α β) (k : α) (v : β) :
    MsMap.contains (MsMap.add m k v) k = true := by
  simp

@[simp] theorem contains_remove_self {α β : Type} [BEq α] [LawfulBEq α] (m : MsMap α β) (k : α) :
    MsMap.contains (MsMap.remove m k) k = false := by
  simp

@[simp] theorem get?_remove {α β : Type} [BEq α] [LawfulBEq α] (m : MsMap α β) (k x : α) :
    MsMap.get? (MsMap.remove m k) x = if x == k then none else MsMap.get? m x := by
  cases m with
  | mk es =>
    unfold MsMap.remove MsMap.get?
    dsimp only
    induction es with
    | nil => simp
    | cons hd tl ih =>
      simp only [List.filter_cons, List.find?_cons]
      by_cases hhk : hd.1 = k
      · simp only [hhk, beq_self_eq_true, Bool.not_true, Bool.false_eq_true, ↓reduceIte, ih]
        by_cases hxk : x = k
        · subst hxk; simp
        · simp [beq_false_of_ne hxk, beq_false_of_ne (Ne.symm hxk)]
      · have hneq : (hd.1 == k) = false := beq_false_of_ne hhk
        simp only [hneq, Bool.not_false, ↓reduceIte, List.find?_cons]
        by_cases hhd : hd.1 = x
        · subst hhd
          simp [hneq]
        · have hhdx : (hd.1 == x) = false := beq_false_of_ne hhd
          simp only [hhdx, Option.map]
          exact ih

@[simp] theorem get?_add {α β : Type} [BEq α] [LawfulBEq α] (m : MsMap α β) (k : α) (v : β) (x : α) :
    MsMap.get? (MsMap.add m k v) x = if x == k then some v else MsMap.get? m x := by
  have hrm := get?_remove m k x
  unfold MsMap.remove MsMap.get? at hrm
  unfold MsMap.add MsMap.get?
  simp only [List.find?_cons]
  by_cases hxk : x = k
  · subst hxk; simp
  · have hkx : (k == x) = false := beq_false_of_ne (Ne.symm hxk)
    have hxk' : (x == k) = false := beq_false_of_ne hxk
    simp only [hkx, hxk', Bool.false_eq_true, ↓reduceIte] at hrm ⊢
    exact hrm

@[simp] theorem get?_add_self {α β : Type} [BEq α] [LawfulBEq α] (m : MsMap α β) (k : α) (v : β) :
    MsMap.get? (MsMap.add m k v) k = some v := by
  simp

@[simp] theorem get?_remove_self {α β : Type} [BEq α] [LawfulBEq α] (m : MsMap α β) (k : α) :
    MsMap.get? (MsMap.remove m k) k = none := by
  simp

theorem length_remove_le {α β : Type} [BEq α] (m : MsMap α β) (k : α) :
    MsMap.length (MsMap.remove m k) ≤ MsMap.length m := by
  unfold MsMap.remove MsMap.length
  exact Int.ofNat_le.mpr (List.length_filter_le _ _)

theorem length_add_le {α β : Type} [BEq α] (m : MsMap α β) (k : α) (v : β) :
    MsMap.length (MsMap.add m k v) ≤ MsMap.length m + 1 := by
  unfold MsMap.add MsMap.length
  have h : List.length (List.filter (fun p : α × β => !(p.1 == k)) m.entries) ≤ List.length m.entries :=
    List.length_filter_le _ _
  simp only [List.length_cons]
  exact Int.ofNat_le.mpr (Nat.succ_le_succ h)

theorem length_add_of_not_contains {α β : Type} [BEq α] [LawfulBEq α]
    (m : MsMap α β) (k : α) (v : β) (h : MsMap.contains m k = false) :
    MsMap.length (MsMap.add m k v) = MsMap.length m + 1 := by
  cases m with
  | mk es =>
    unfold MsMap.contains at h
    unfold MsMap.add MsMap.length
    simp only [List.length_cons]
    have hFilt : List.filter (fun p : α × β => !(p.1 == k)) es = es := by
      induction es with
      | nil => rfl
      | cons hd tl ih =>
        simp only [List.any_cons, Bool.or_eq_false_iff] at h
        have hNe : (hd.1 == k) = false := h.1
        simp only [List.filter_cons, hNe, Bool.not_false, ↓reduceIte, ih h.2]
    rw [hFilt]
    omega

@[simp] theorem contains_addDefault {α β : Type} [BEq α] [LawfulBEq α]
    (m : MsMap α β) (k : α) (v : β) (x : α) :
    MsMap.contains (MsMap.addDefault m k v) x = (x == k || MsMap.contains m x) := by
  unfold MsMap.addDefault
  by_cases hk : MsMap.contains m k = true
  · simp only [hk, ↓reduceIte]
    by_cases hxk : x = k
    · subst hxk; simp [hk]
    · simp [beq_false_of_ne hxk]
  · simp only [hk, Bool.false_eq_true, ↓reduceIte]
    unfold MsMap.contains
    simp only [List.any_cons]
    by_cases hxk : x = k
    · subst hxk; simp
    · simp [beq_false_of_ne hxk, beq_false_of_ne (Ne.symm hxk)]

@[simp] theorem get?_addDefault {α β : Type} [BEq α] [LawfulBEq α]
    (m : MsMap α β) (k : α) (v : β) (x : α) :
    MsMap.get? (MsMap.addDefault m k v) x =
      if MsMap.contains m k then MsMap.get? m x
      else if x == k then some v else MsMap.get? m x := by
  unfold MsMap.addDefault
  by_cases hk : MsMap.contains m k = true
  · simp [hk]
  · simp only [hk, Bool.false_eq_true, ↓reduceIte]
    unfold MsMap.get?
    simp only [List.find?_cons]
    by_cases hxk : x = k
    · subst hxk; simp
    · have hkx : (k == x) = false := beq_false_of_ne (Ne.symm hxk)
      have hxk' : (x == k) = false := beq_false_of_ne hxk
      simp [hkx, hxk']

theorem length_addDefault_le {α β : Type} [BEq α] (m : MsMap α β) (k : α) (v : β) :
    MsMap.length (MsMap.addDefault m k v) ≤ MsMap.length m + 1 := by
  unfold MsMap.addDefault MsMap.length
  split
  · omega
  · simp only [List.length_cons]; omega

theorem length_addDefault_of_not_contains {α β : Type} [BEq α]
    (m : MsMap α β) (k : α) (v : β) (h : MsMap.contains m k = false) :
    MsMap.length (MsMap.addDefault m k v) = MsMap.length m + 1 := by
  unfold MsMap.addDefault MsMap.length
  simp only [h, Bool.false_eq_true, ↓reduceIte, List.length_cons]
  omega

grind_pattern length_nonneg => MsMap.length m
grind_pattern length_remove_le => MsMap.length (MsMap.remove m k)
grind_pattern length_add_le => MsMap.length (MsMap.add m k v)
grind_pattern length_add_of_not_contains => MsMap.length (MsMap.add m k v)
grind_pattern length_addDefault_le => MsMap.length (MsMap.addDefault m k v)
grind_pattern length_addDefault_of_not_contains => MsMap.length (MsMap.addDefault m k v)

@[simp] theorem length_add_empty {α β : Type} [BEq α] (k : α) (v : β) :
    MsMap.length (MsMap.add MsMap.empty k v) = 1 := rfl

@[simp] theorem length_addDefault_empty {α β : Type} [BEq α] (k : α) (v : β) :
    MsMap.length (MsMap.addDefault MsMap.empty k v) = 1 := rfl

@[simp] theorem isEmpty_iff_length_zero {α β : Type} (m : MsMap α β) :
    MsMap.isEmpty m = decide (MsMap.length m = 0) := by
  cases m with
  | mk es =>
    unfold MsMap.isEmpty MsMap.length
    cases es with
    | nil => rfl
    | cons hd tl =>
      simp only [List.isEmpty_cons, List.length_cons, Bool.false_eq, decide_eq_false_iff_not]
      intro h; cases h

def Valid {α β : Type} (m : MsMap α β) : Prop :=
  (m.entries.map Prod.fst).Nodup

@[simp] theorem valid_empty {α β : Type} :
    MsMap.Valid (MsMap.empty : MsMap α β) := List.nodup_nil

@[simp] theorem valid_clear {α β : Type} (m : MsMap α β) :
    MsMap.Valid (MsMap.clear m) := List.nodup_nil

private theorem mem_map_fst_iff_any {α β : Type} [BEq α] [LawfulBEq α]
    (es : List (α × β)) (k : α) :
    k ∈ es.map Prod.fst ↔ es.any (fun p => p.1 == k) = true := by
  induction es with
  | nil => simp
  | cons hd tl ih =>
    simp only [List.map_cons, List.mem_cons, List.any_cons, Bool.or_eq_true, beq_iff_eq, ih]
    constructor
    · rintro (rfl | h)
      · exact Or.inl rfl
      · exact Or.inr h
    · rintro (h | h)
      · exact Or.inl h.symm
      · exact Or.inr h

private theorem map_fst_filter_ne {α β : Type} [BEq α] (es : List (α × β)) (k : α) :
    (List.filter (fun p : α × β => !(p.1 == k)) es).map Prod.fst =
      List.filter (fun x : α => !(x == k)) (es.map Prod.fst) := by
  induction es with
  | nil => rfl
  | cons hd tl ih =>
    simp only [List.filter_cons, List.map_cons]
    cases (hd.1 == k) <;> simp [ih]

private theorem nodup_filter {α : Type} (p : α → Bool) {xs : List α} (h : xs.Nodup) :
    (xs.filter p).Nodup := by
  induction xs with
  | nil => exact List.nodup_nil
  | cons hd tl ih =>
    rw [List.nodup_cons] at h
    simp only [List.filter_cons]
    cases p hd
    · simp only [Bool.false_eq_true, ↓reduceIte]
      exact ih h.2
    · simp only [↓reduceIte]
      rw [List.nodup_cons]
      exact ⟨fun hm => h.1 (List.mem_filter.mp hm).1, ih h.2⟩

theorem valid_remove {α β : Type} [BEq α] {m : MsMap α β} (h : MsMap.Valid m) (k : α) :
    MsMap.Valid (MsMap.remove m k) := by
  unfold MsMap.Valid MsMap.remove at *
  rw [map_fst_filter_ne]
  exact nodup_filter _ h

theorem valid_add {α β : Type} [BEq α] [LawfulBEq α] {m : MsMap α β}
    (h : MsMap.Valid m) (k : α) (v : β) :
    MsMap.Valid (MsMap.add m k v) := by
  unfold MsMap.Valid MsMap.add at *
  simp only [List.map_cons, List.nodup_cons, map_fst_filter_ne]
  refine ⟨?_, nodup_filter _ h⟩
  intro hm
  have hmem := List.mem_filter.mp hm
  simp at hmem

theorem valid_addDefault {α β : Type} [BEq α] [LawfulBEq α] {m : MsMap α β}
    (h : MsMap.Valid m) (k : α) (v : β) :
    MsMap.Valid (MsMap.addDefault m k v) := by
  unfold MsMap.Valid MsMap.addDefault at *
  by_cases hk : MsMap.contains m k = true
  · simp only [hk, ↓reduceIte]
    exact h
  · simp only [hk, Bool.false_eq_true, ↓reduceIte, List.map_cons, List.nodup_cons]
    refine ⟨?_, h⟩
    intro hm
    exact hk ((mem_map_fst_iff_any m.entries k).mp hm)

private theorem length_filter_map_fst_ne_of_nodup {α β : Type} [BEq α] [LawfulBEq α]
    {es : List (α × β)} (hnd : (es.map Prod.fst).Nodup) (k : α) :
    (List.filter (fun p : α × β => !(p.1 == k)) es).length =
      if es.any (fun p => p.1 == k) then es.length - 1 else es.length := by
  induction es with
  | nil => simp
  | cons hd tl ih =>
    simp only [List.map_cons, List.nodup_cons] at hnd
    have htl := ih hnd.2
    simp only [List.filter_cons, List.any_cons]
    by_cases hhk : hd.1 = k
    · subst hhk
      have hnot : tl.any (fun p => p.1 == hd.1) = false := by
        cases hc : tl.any (fun p => p.1 == hd.1)
        · rfl
        · exact absurd ((mem_map_fst_iff_any tl hd.1).mpr hc) hnd.1
      simp only [beq_self_eq_true, Bool.not_true, Bool.false_eq_true, ↓reduceIte, Bool.true_or,
                 List.length_cons, Nat.add_sub_cancel, hnot] at htl ⊢
      exact htl
    · have hne : (hd.1 == k) = false := beq_false_of_ne hhk
      simp only [hne, Bool.not_false, ↓reduceIte, Bool.false_or, List.length_cons]
      cases hc : tl.any (fun p => p.1 == k)
      · simp only [hc, Bool.false_eq_true, ↓reduceIte] at htl ⊢
        omega
      · have hm : k ∈ tl.map Prod.fst := (mem_map_fst_iff_any tl k).mpr hc
        have hpos : 0 < tl.length := by
          have := List.length_pos_of_mem hm
          simpa [List.length_map] using this
        simp only [hc, ↓reduceIte] at htl ⊢
        omega

theorem length_remove_of_valid {α β : Type} [BEq α] [LawfulBEq α] {m : MsMap α β}
    (h : MsMap.Valid m) (k : α) :
    MsMap.length (MsMap.remove m k) =
      if MsMap.contains m k then MsMap.length m - 1 else MsMap.length m := by
  cases m with
  | mk es =>
    unfold MsMap.Valid at h
    unfold MsMap.remove MsMap.length MsMap.contains
    dsimp only at h ⊢
    rw [length_filter_map_fst_ne_of_nodup h k]
    cases hc : es.any (fun p => p.1 == k)
    · simp
    · have hm : k ∈ es.map Prod.fst := (mem_map_fst_iff_any es k).mpr hc
      have hpos : 0 < es.length := by
        have := List.length_pos_of_mem hm
        simpa [List.length_map] using this
      simp only [↓reduceIte]
      omega

theorem length_add_of_valid {α β : Type} [BEq α] [LawfulBEq α] {m : MsMap α β}
    (h : MsMap.Valid m) (k : α) (v : β) :
    MsMap.length (MsMap.add m k v) =
      if MsMap.contains m k then MsMap.length m else MsMap.length m + 1 := by
  cases m with
  | mk es =>
    unfold MsMap.Valid at h
    unfold MsMap.add MsMap.length MsMap.contains
    dsimp only at h ⊢
    simp only [List.length_cons]
    rw [length_filter_map_fst_ne_of_nodup h k]
    cases hc : es.any (fun p => p.1 == k)
    · simp
    · have hm : k ∈ es.map Prod.fst := (mem_map_fst_iff_any es k).mpr hc
      have hpos : 0 < es.length := by
        have := List.length_pos_of_mem hm
        simpa [List.length_map] using this
      simp only [↓reduceIte]
      omega

theorem length_addDefault {α β : Type} [BEq α] (m : MsMap α β) (k : α) (v : β) :
    MsMap.length (MsMap.addDefault m k v) =
      if MsMap.contains m k then MsMap.length m else MsMap.length m + 1 := by
  unfold MsMap.addDefault MsMap.length
  split
  · rfl
  · simp only [List.length_cons]; omega

theorem get?_eq_some_mem {α β : Type} [BEq α] [LawfulBEq α] {m : MsMap α β} {k : α} {v : β}
    (h : MsMap.get? m k = some v) :
    (k, v) ∈ m.entries := by
  cases m with
  | mk es =>
    unfold MsMap.get? at h
    dsimp only at h ⊢
    induction es with
    | nil => simp at h
    | cons hd tl ih =>
      simp only [List.find?_cons] at h
      by_cases hhk : hd.1 = k
      · simp only [hhk, beq_self_eq_true, Option.map_some, Option.some.injEq] at h
        rcases hd with ⟨pk, pv⟩
        dsimp only at hhk h
        subst hhk; subst h
        exact List.mem_cons_self
      · have hne : (hd.1 == k) = false := beq_false_of_ne hhk
        simp only [hne] at h
        exact List.mem_cons_of_mem hd (ih h)

theorem length_pos_of_contains {α β : Type} [BEq α] [LawfulBEq α] {m : MsMap α β} {k : α}
    (h : MsMap.contains m k = true) :
    0 < MsMap.length m := by
  cases m with
  | mk es =>
    unfold MsMap.contains at h
    unfold MsMap.length
    dsimp only at h ⊢
    have hm : k ∈ es.map Prod.fst := (mem_map_fst_iff_any es k).mpr h
    have hpos : 0 < es.length := by
      have := List.length_pos_of_mem hm
      simpa [List.length_map] using this
    omega

grind_pattern valid_add => MsMap.Valid (MsMap.add m k v)
grind_pattern valid_addDefault => MsMap.Valid (MsMap.addDefault m k v)
grind_pattern valid_remove => MsMap.Valid (MsMap.remove m k)
grind_pattern length_remove_of_valid => MsMap.length (MsMap.remove m k)
grind_pattern length_add_of_valid => MsMap.length (MsMap.add m k v)
grind_pattern length_addDefault => MsMap.length (MsMap.addDefault m k v)
grind_pattern get?_eq_some_mem => MsMap.get? m k, some v
grind_pattern length_pos_of_contains => MsMap.contains m k

end MsMap

/-! ### `List` helper lemmas for `getD`, `set`, and `append` -/

theorem list_getD_append_left {α : Type} (xs ys : List α) (i : Nat) (d : α) (hi : i < xs.length) :
    (xs ++ ys).getD i d = xs.getD i d := by
  simp [List.getD_eq_getElem?_getD, List.getElem?_append_left hi]

theorem list_getD_append_right {α : Type} (xs ys : List α) (i : Nat) (d : α) (hi : xs.length ≤ i) :
    (xs ++ ys).getD i d = ys.getD (i - xs.length) d := by
  simp [List.getD_eq_getElem?_getD, List.getElem?_append_right hi]

theorem list_getD_set_eq {α : Type} (xs : List α) (i : Nat) (v d : α) (hi : i < xs.length) :
    (xs.set i v).getD i d = v := by
  simp [List.getD_eq_getElem?_getD, List.getElem?_set_self hi]

theorem list_getD_set_ne {α : Type} (xs : List α) (i j : Nat) (v d : α) (hne : i ≠ j) :
    (xs.set i v).getD j d = xs.getD j d := by
  simp [List.getD_eq_getElem?_getD, List.getElem?_set_ne hne]

theorem list_getD_mem_of_lt {α : Type} (xs : List α) (i : Nat) (d : α) (hi : i < xs.length) :
    xs.getD i d ∈ xs := by
  rw [List.getD_eq_getElem?_getD, List.getElem?_eq_getElem hi]
  exact List.getElem_mem hi

grind_pattern list_getD_mem_of_lt => xs.getD i d

end Manuscript
