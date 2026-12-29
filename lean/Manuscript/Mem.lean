/-
  Manuscript.Mem: Representation-aware structured memory model for Manuscript MIR.
  Supports stack slots, heap buffers, record field projections, alternative payload
  projections (`PtrField MI_ALTFIELD`), closure captures, byte/element offsets,
  mem.copy, move.out, clone, drop (unconditional and conditional), and release.
-/
import Manuscript.Types

namespace Manuscript

/-- Allocation lifetime class. -/
inductive AllocKind where
  | slot       -- stack slot (`MOP_Slot`, `MOP_PtrOf`)
  | heap       -- typed heap allocation (boxed alt/closure/iface/shared)
  | heapBuf    -- byte-addressed raw heap buffer (`msrt_alloc`, `msrt_realloc`)
  | constBlob  -- immutable constant bytes / view
  deriving Repr, DecidableEq, Inhabited

/-- One live or freed allocation cell in the abstract memory store. -/
structure Cell where
  kind : AllocKind
  val : Val
  alive : Bool := true
  byteSize : Nat := 0
  deriving Inhabited

/-- Abstract machine state for Manuscript MIR execution. -/
structure Mem where
  nextId : Nat := 1
  cells : List (Nat × Cell) := []
  faultPosted : Option String := none
  shieldDepth : Nat := 0
  unwinding : Bool := false
  ioLog : List String := []
  deriving Inhabited

namespace Mem

def empty : Mem := {}

def lookupCell (m : Mem) (id : Nat) : Option Cell :=
  match m.cells.find? (fun p => p.1 == id) with
  | some (_, c) => some c
  | none => none

def updateCell (m : Mem) (id : Nat) (c : Cell) : Mem :=
  let rec go : List (Nat × Cell) → List (Nat × Cell)
    | [] => [(id, c)]
    | (k, v) :: rest => if k == id then (k, c) :: rest else (k, v) :: go rest
  { m with cells := go m.cells }

/-- Allocate a fresh stack slot initialized with `init`. -/
def allocSlot (m : Mem) (init : Val := .undef) (byteSize : Nat := 0) : Addr × Mem :=
  let id := m.nextId
  let cell : Cell := { kind := .slot, val := init, alive := true, byteSize := byteSize }
  (.loc id [], { m with nextId := id + 1, cells := (id, cell) :: m.cells })

/-- Allocate a fresh typed heap cell initialized with `init`. -/
def allocHeap (m : Mem) (init : Val := .undef) (byteSize : Nat := 0) : Addr × Mem :=
  let id := m.nextId
  let cell : Cell := { kind := .heap, val := init, alive := true, byteSize := byteSize }
  (.loc id [], { m with nextId := id + 1, cells := (id, cell) :: m.cells })

/-- Allocate a fresh byte-addressed heap buffer (`msrt_alloc` / `msrt_realloc`). -/
def allocHeapBuf (m : Mem) (elems : List Val) (byteSize : Nat := 0) : Addr × Mem :=
  let id := m.nextId
  let cell : Cell := { kind := .heapBuf, val := .array elems, alive := true, byteSize := byteSize }
  (.loc id [], { m with nextId := id + 1, cells := (id, cell) :: m.cells })

/-- Mark a heap/slot allocation as freed (no-op on null or constant blobs). -/
def freeAddr (m : Mem) (a : Addr) : Mem :=
  match a with
  | .null => m
  | .loc id _ =>
    match m.lookupCell id with
    | some c =>
      if c.kind == .constBlob then m
      else m.updateCell id { c with alive := false }
    | none => m

/-- Read a nested value along a `PathSeg` projection list. -/
def readPath (v : Val) : List PathSeg → Option Val
  | [] => some v
  | seg :: rest =>
    match seg, v with
    | .field idx, .record _ fs =>
      match fs[idx]? with
      | some fv => readPath fv rest
      | none => none
    | .altField caseIdx fieldIdx, .alt _ tag fs =>
      if tag == caseIdx then
        match fs[fieldIdx]? with
        | some fv => readPath fv rest
        | none => none
      else none
    | .capture idx, .closure _ caps =>
      match caps[idx]? with
      | some cv => readPath cv rest
      | none => none
    | .byteOffset off, .str bs =>
      if off ≥ 0 then
        let i := off.toNat
        match bs[i]? with
        | some b => readPath (.int .uint8 (Int.ofNat b.toNat)) rest
        | none =>
          -- Inline string ownership word read emitted by `lower_str_drops` (bit 62 => inline/view).
          if off == 8 then readPath (.int .int (1 <<< 62)) rest else none
      else none
    | .byteOffset off, .array elems =>
      if off ≥ 0 then
        let i := off.toNat
        match elems[i]? with
        | some ev => readPath ev rest
        | none => none
      else none
    | .byteOffset 0, v => readPath v rest
    | _, _ => none

/-- Update a nested value along a `PathSeg` projection list. -/
def writePath (root : Val) (path : List PathSeg) (newVal : Val) : Option Val :=
  match path with
  | [] => some newVal
  | seg :: rest =>
    match seg, root with
    | .field idx, .record tid fs =>
      let cur := fs[idx]?.getD .undef
      match writePath cur rest newVal with
      | some updated => some (.record tid (Val.listSet fs idx updated))
      | none => none
    | .altField caseIdx fieldIdx, .alt aid tag fs =>
      if tag == caseIdx then
        let cur := fs[fieldIdx]?.getD .undef
        match writePath cur rest newVal with
        | some updated => some (.alt aid tag (Val.listSet fs fieldIdx updated))
        | none => none
      else none
    | .capture idx, .closure fid caps =>
      let cur := caps[idx]?.getD .undef
      match writePath cur rest newVal with
      | some updated => some (.closure fid (Val.listSet caps idx updated))
      | none => none
    | .byteOffset off, .array elems =>
      if off ≥ 0 then
        let i := off.toNat
        let cur := elems[i]?.getD .undef
        match writePath cur rest newVal with
        | some updated => some (.array (Val.listSet elems i updated))
        | none => none
      else none
    | .byteOffset off, .str bs =>
      if off ≥ 0 then
        match newVal.asIntVal? with
        | some b =>
          let i := off.toNat
          let byte : UInt8 := UInt8.ofNat (b.toNat % 256)
          let rec setByte : List UInt8 → Nat → List UInt8
            | [], 0 => [byte]
            | [], n + 1 => 0 :: setByte [] n
            | _ :: tl, 0 => byte :: tl
            | hd :: tl, n + 1 => hd :: setByte tl n
          some (.str (setByte bs i))
        | none => none
      else none
    | .byteOffset 0, _ => writePath root rest newVal
    | _, _ => none

/-- Load from structured address `a`. -/
def load (m : Mem) (a : Addr) : Option Val :=
  match a with
  | .null => none
  | .loc id path =>
    match m.lookupCell id with
    | some c =>
      if !c.alive then none
      else match path, c.kind with
      | [], .heapBuf =>
        match c.val with
        | .array elems => elems[0]?
        | v => some v
      | _, _ => readPath c.val path
    | none => none

/-- Store `v` to structured address `a`. -/
def store (m : Mem) (a : Addr) (v : Val) : Option Mem :=
  match a with
  | .null => none
  | .loc id path =>
    match m.lookupCell id with
    | some c =>
      if !c.alive then none
      else
        let updatedOpt : Option Val := match path, c.kind with
          | [], .heapBuf =>
            match c.val with
            | .array elems => some (.array (Val.listSet elems 0 v))
            | _ => some (.array [v])
          | _, _ => writePath c.val path v
        match updatedOpt with
        | some updated => some (m.updateCell id { c with val := updated })
        | none => none
    | none => none

/-- Move out of slot `a`: returns stored value and marks slot `.undef`. -/
def moveOut (m : Mem) (a : Addr) : Option (Val × Mem) :=
  match m.load a with
  | some v =>
    match m.store a .undef with
    | some m' => some (v, m')
    | none => none
  | none => none

/-- Copy value between addresses (`MOP_MemCopy`). -/
def memCopy (m : Mem) (dst src : Addr) : Option Mem :=
  match m.load src with
  | some v => m.store dst v
  | none => none

/-- Deep value clone (`MOP_Clone`): pure functional values are already persistent! -/
def cloneVal (v : Val) (m : Mem) : Val × Mem :=
  (v, m)

/-- Record a posted fault message in memory state. -/
def postFault (m : Mem) (msg : String) : Mem :=
  { m with faultPosted := some msg }

/-- Fundamental memory frame lemmas for automatic simplification. -/

@[simp]
theorem lookupCell_allocSlot_self (m : Mem) (init : Val) (sz : Nat) :
    (m.allocSlot init sz).2.lookupCell m.nextId =
      some { kind := .slot, val := init, alive := true, byteSize := sz } := by
  simp [allocSlot, lookupCell]

@[simp]
theorem load_allocSlot_self (m : Mem) (init : Val) (sz : Nat) :
    (m.allocSlot init sz).2.load (m.allocSlot init sz).1 = some init := by
  simp [allocSlot, load, lookupCell, readPath]

theorem lookupCell_updateCell_self (m : Mem) (id : Nat) (c : Cell) :
    (m.updateCell id c).lookupCell id = some c := by
  unfold updateCell lookupCell
  induction m.cells with
  | nil => simp [updateCell.go]
  | cons hd tl ih =>
    rcases hd with ⟨k, v⟩
    simp only [updateCell.go]
    by_cases h : (k == id) = true
    · simp [h]
    · simp [h, ih]

theorem lookupCell_updateCell_ne (m : Mem) (id id' : Nat) (c : Cell) (hne : id ≠ id') :
    (m.updateCell id c).lookupCell id' = m.lookupCell id' := by
  unfold updateCell lookupCell
  induction m.cells with
  | nil =>
    have hne' : (id == id') = false := beq_false_of_ne hne
    simp [updateCell.go, hne']
  | cons hd tl ih =>
    rcases hd with ⟨k, v⟩
    simp only [updateCell.go]
    by_cases hk : (k == id) = true
    · have hkid : k = id := eq_of_beq hk
      subst hkid
      have hne' : (k == id') = false := beq_false_of_ne hne
      simp [hne']
    · by_cases hk' : (k == id') = true
      · simp [hk, hk']
      · simp [hk, hk', ih]

@[simp]
theorem load_store_root (m m' : Mem) (id : Nat) (v : Val)
    (h : m.store (.loc id []) v = some m') :
    m'.load (.loc id []) = some v := by
  unfold store at h
  cases hc : m.lookupCell id with
  | none => simp [hc] at h
  | some c =>
    rcases c with ⟨ckind, cval, calive, csz⟩
    cases calive
    · simp [hc] at h
    · cases ckind
      · simp [hc, writePath] at h; subst h; simp [load, lookupCell_updateCell_self, readPath]
      · simp [hc, writePath] at h; subst h; simp [load, lookupCell_updateCell_self, readPath]
      · cases cval <;> simp [hc] at h <;> subst h <;> simp [load, lookupCell_updateCell_self]
        case array xs =>
          cases xs <;> simp [Val.listSet]
      · simp [hc, writePath] at h; subst h; simp [load, lookupCell_updateCell_self, readPath]

end Mem

end Manuscript
