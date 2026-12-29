/-
  Manuscript.Ops: Exact formal AST and single-instruction semantics for all 30 MIR ops
  in `src/compiler/mir/mir_ops.def` and all 6 terminators in `src/compiler/mir/mir.h`.
-/
import Manuscript.Mem

namespace Manuscript

/-- All 20 binary operations (`MirBin` in `mir.h`). -/
inductive MirBin where
  | add | sub | mul | and | or | xor | sdiv | srem | fdiv
  | smin | smax | umin | umax | fmin | fmax
  | shl | lshr | ashr | rotl | rotr
  deriving Repr, DecidableEq, Inhabited

/-- All 12 checked operations (`MirIChk` in `mir.h`). -/
inductive MirIChk where
  | iadd | isub | imul
  | uadd | usub | umul
  | sdiv | srem | udiv | urem
  | narrow | bounds
  deriving Repr, DecidableEq, Inhabited

/-- All 9 cast sub-kinds (`MirCast` in `mir.h`) plus `plain` (`MI_NONE`). -/
inductive MirCast where
  | plain
  | i2f | u2f | f2iOpt | narrowOpt | b2i | fbits | bitsf | altPlain | altBorrow
  deriving Repr, DecidableEq, Inhabited

/-- All 10 comparison predicates (`MirCc` in `mir.h`). -/
inductive MirCc where
  | eq | ne | lt | le | gt | ge | ult | ule | ugt | uge
  deriving Repr, DecidableEq, Inhabited

/-- All 10 unary operations (`MirUnary` in `mir.h`). -/
inductive MirUnary where
  | neg | sqrt | abs | floor | ceil | trunc | clz | ctz | popcnt | not
  deriving Repr, DecidableEq, Inhabited

/-- All 4 `Leaf` word projections (`MirWord` in `mir.h`). -/
inductive MirWord where
  | len | cap | data | table
  deriving Repr, DecidableEq, Inhabited

/-- All 11 SIMD vector operations (`MirVec` in `mir.h`). -/
inductive MirVec where
  | splat | lane | rot | zipLo | zipHi | even | odd | reverse | any | all | mask
  deriving Repr, DecidableEq, Inhabited

/-- Constant payload for `MOP_Const`. -/
inductive ConstData where
  | int (ty : MirTyKind) (v : Int)
  | float (is32 : Bool) (bits : UInt64) (v : Float)
  | bool (b : Bool)
  | str (bytes : List UInt8)
  | bytesBlob (bytes : List UInt8)
  | constView (elems : List Val)
  | void
  | undef (owned : Bool)
  deriving Inhabited

/-- Field projection target for `MOP_PtrField`. -/
inductive FieldTarget where
  | recordField (typeId fieldIdx : Nat)
  | capture (idx : Nat)
  | altField (altId caseIdx fieldIdx : Nat)
  deriving Repr, DecidableEq, Inhabited

/-- `MOP_Release` sub-form. -/
inductive ReleaseKind where
  | typeMask (typeId : Nat) (mask : List Bool)
  | altMask (altId caseIdx : Nat) (mask : List Bool)
  | forget
  | ifaceDestroy
  deriving Repr, DecidableEq, Inhabited

/-- `MOP_IfaceNew` sub-form. -/
inductive IfaceOp where
  | own (vtableId : Nat)
  | borrow (vtableId : Nat)
  | isType (vtableId : Nat)
  | copyToHeap
  deriving Repr, DecidableEq, Inhabited

/-- `MOP_Call` target kind. -/
inductive CallTarget where
  | direct (funcId : Nat)
  | ext (name : String)
  | method (ifaceId methodIdx : Nat)
  | indirect
  deriving Repr, DecidableEq, Inhabited

/-- `MOP_StaticAddr` sub-form. -/
inductive StaticTarget where
  | func (funcId : Nat)
  | typeDesc (tyId : Nat)
  | shape (tyId : Nat)
  deriving Repr, DecidableEq, Inhabited

/-- All 30 MIR instructions (`src/compiler/mir/mir_ops.def`), 1-to-1. -/
inductive MirOp where
  | const (data : ConstData)
  | faultSite (msg : String)
  | bin (kind : MirBin) (resTy : MirTyKind)
  | chk (kind : MirIChk) (resTy : MirTyKind)
  | conv (kind : MirCast) (srcTy dstTy : MirTyKind)
  | cmp (cc : MirCc)
  | unary (kind : MirUnary) (resTy : MirTyKind)
  | leaf (word : MirWord)
  | select
  | vec (kind : MirVec) (rot : Int := 0) (lanes : Nat := 0)
  | typeNew (typeId : Nat)
  | typeGet (typeId fieldIdx : Nat)
  | altNew (altId caseIdx : Nat) (isView : Bool := false)
  | altTag
  | altGet (altId caseIdx fieldIdx : Nat) (isTake : Bool := false)
  | release (kind : ReleaseKind)
  | memCopy
  | closureNew (funcId : Nat)
  | ifaceNew (op : IfaceOp)
  | clone
  | drop (conditional : Bool := false)
  | moveOut
  | slot (byteSize : Nat := 0) (initTy : MirTyKind := .void)
  | load (unaligned : Bool := false) (isTake : Bool := false) (ty : MirTyKind := .int)
  | store (unaligned : Bool := false) (isPut : Bool := false)
  | ptrField (target : FieldTarget)
  | ptrAdd
  | ptrOf
  | call (target : CallTarget) (retTy : MirTyKind := .void)
  | staticAddr (target : StaticTarget)
  | stackNear
  deriving Inhabited

/-- A single SSA instruction in a MIR block. -/
structure MirInst where
  res : Option Nat := none
  op : MirOp
  args : List Nat := []
  line : Nat := 0
  deriving Inhabited

/-- Branch target with block arguments (SSA phi arguments). -/
structure MirTarget where
  block : Nat
  args : List Nat := []
  deriving Repr, DecidableEq, Inhabited

/-- All 6 MIR block terminators (`MirTermKind` in `mir.h`). -/
inductive MirTerm where
  | br (target : MirTarget)
  | condBr (cond : Nat) (tTarget fTarget : MirTarget)
  | switch (scrut : Nat) (cases : List (Int × MirTarget)) (defaultTarget : MirTarget)
  | ret (val : Option Nat)
  | fault (msg : String := "posted")
  | unreachable
  deriving Repr, DecidableEq, Inhabited

/-- A single basic block with SSA block parameters, instructions, and terminator. -/
structure MirBlock where
  id : Nat
  params : List Nat := []
  insts : List MirInst := []
  term : MirTerm := .unreachable
  cold : Bool := false
  deriving Inhabited

/-- Interface vtable mapping method slots to MIR function ids. -/
structure MirVtable where
  id : Nat
  name : String
  ifaceId : Nat
  methods : List Nat
  deriving Repr, DecidableEq, Inhabited

/-- Record type metadata (field names & count). -/
structure MirTypeDef where
  id : Nat
  name : String
  fields : List (String × MirTyKind) := []
  isList : Bool := false
  isMap : Bool := false
  isSet : Bool := false
  isBytes : Bool := false
  deriving Repr, DecidableEq, Inhabited

/-- Alternative (enum/Optional/Result) metadata. -/
structure MirAltDef where
  id : Nat
  name : String
  cases : List (String × Nat) := []
  isOption : Bool := false
  isResult : Bool := false
  deriving Repr, DecidableEq, Inhabited

/-- A complete MIR function. -/
structure MirFunc where
  id : Nat
  name : String
  display : String := ""
  file : String := ""
  line : Nat := 0
  paramTypes : List MirTyKind := []
  retType : MirTyKind := .void
  blocks : List MirBlock := []
  isGlue : Bool := false
  deriving Inhabited

/-- A complete lowered MIR module. -/
structure MirModule where
  name : String := ""
  types : List MirTypeDef := []
  alts : List MirAltDef := []
  vtables : List MirVtable := []
  funcs : List MirFunc := []
  entry : Option Nat := none
  deriving Inhabited

/-! ## Pure Single-Op Semantics -/

/-- Exact truncating signed integer division (rounds toward zero, matching C/LLVM `sdiv`). -/
def truncDiv (a b : Int) : Int :=
  Int.tdiv a b

/-- Exact truncating signed integer remainder (`a - tdiv(a,b)*b`, matching C/LLVM `srem`). -/
def truncRem (a b : Int) : Int :=
  Int.tmod a b

/-- Count leading zeros of a 64-bit unsigned word. -/
def clz64 (u : UInt64) : Nat :=
  let rec go (i : Nat) (acc : Nat) : Nat :=
    match i with
    | 0 => acc
    | n + 1 =>
      if ((u >>> UInt64.ofNat n) &&& 1) == 1 then acc
      else go n (acc + 1)
  go 64 0

/-- Count trailing zeros of a 64-bit unsigned word. -/
def ctz64 (u : UInt64) : Nat :=
  let rec go (i : Nat) : Nat :=
    if i ≥ 64 then 64
    else if ((u >>> UInt64.ofNat i) &&& 1) == 1 then i
    else go (i + 1)
  go 0

/-- Population count (number of set bits) of a 64-bit unsigned word. -/
def popcnt64 (u : UInt64) : Nat :=
  let rec go (i : Nat) (acc : Nat) : Nat :=
    match i with
    | 0 => acc
    | n + 1 => go n (acc + if ((u >>> UInt64.ofNat n) &&& 1) == 1 then 1 else 0)
  go 64 0

/-- 64-bit rotate left (count taken modulo 64). -/
def rotl64 (u amt : UInt64) : UInt64 :=
  let k := amt.toNat % 64
  if k == 0 then u else (u <<< UInt64.ofNat k) ||| (u >>> UInt64.ofNat (64 - k))

/-- 64-bit rotate right (count taken modulo 64). -/
def rotr64 (u amt : UInt64) : UInt64 :=
  let k := amt.toNat % 64
  if k == 0 then u else (u >>> UInt64.ofNat k) ||| (u <<< UInt64.ofNat (64 - k))

/-- Exact semantics of `MOP_Bin` on scalar operands. -/
def evalBinScalar (kind : MirBin) (resTy : MirTyKind) (a b : Val) : Option Val :=
  match a, b with
  | .float is32 x, .float _ y =>
    let r : Float := match kind with
      | .add => x + y
      | .sub => x - y
      | .mul => x * y
      | .fdiv => x / y
      | .fmin => if x < y then x else y
      | .fmax => if x > y then x else y
      | _ => 0.0
    some (.float is32 r)
  | .bool x, .bool y =>
    match kind with
    | .and => some (.bool (x && y))
    | .or => some (.bool (x || y))
    | .xor => some (.bool (x != y))
    | _ => none
  | _, _ =>
    match a.asIntVal?, b.asIntVal? with
    | some x, some y =>
      let ux := MirTyKind.toU64 x
      let uy := MirTyKind.toU64 y
      let shiftAmt := UInt64.ofNat (uy.toNat % 64)
      let shiftTy : MirTyKind := if resTy == .uint64 then .uint64 else .int
      let res : Int := match kind with
        | .add => resTy.wrap (x + y)
        | .sub => resTy.wrap (x - y)
        | .mul => resTy.wrap (x * y)
        | .and => MirTyKind.ofU64 resTy (ux &&& uy)
        | .or => MirTyKind.ofU64 resTy (ux ||| uy)
        | .xor => MirTyKind.ofU64 resTy (ux ^^^ uy)
        | .sdiv => if y == 0 then 0 else resTy.wrap (truncDiv x y)
        | .srem => if y == 0 then 0 else resTy.wrap (truncRem x y)
        | .smin => if x ≤ y then x else y
        | .smax => if x ≥ y then x else y
        | .umin => if ux ≤ uy then x else y
        | .umax => if ux ≥ uy then x else y
        | .shl => MirTyKind.ofU64 shiftTy (ux <<< shiftAmt)
        | .lshr => MirTyKind.ofU64 shiftTy (ux >>> shiftAmt)
        | .ashr =>
          let s := (uy.toNat % 64)
          shiftTy.wrap (Int.fdiv (MirTyKind.int.wrap x) ((2 : Int) ^ s))
        | .rotl => MirTyKind.ofU64 resTy (rotl64 ux uy)
        | .rotr => MirTyKind.ofU64 resTy (rotr64 ux uy)
        | _ => 0
      some (.int resTy res)
    | _, _ => none

/-- Exact semantics of `MOP_Bin` on scalar or vector operands. -/
def evalBin (kind : MirBin) (resTy : MirTyKind) (a b : Val) : Option Val :=
  match a, b with
  | .vec lt xs, .vec _ ys =>
    let pairs := xs.zip ys
    let results := pairs.filterMap (fun (x, y) =>
      match evalBinScalar kind lt x y with
      | some (.int t v) => some (.int t (if kind == .shl then lt.wrap v else v))
      | other => other)
    if results.length == pairs.length then some (.vec lt results) else none
  | _, _ => evalBinScalar kind resTy a b

/-- Exact semantics of all 12 `MOP_Chk` ops. Returns `Except.error faultMsg` iff the check faults. -/
def evalChk (kind : MirIChk) (resTy : MirTyKind) (args : List Val) : Except String Val :=
  match kind, args with
  | .iadd, [a, b] =>
    match a.asIntVal?, b.asIntVal? with
    | some x, some y =>
      let r := x + y
      if resTy.inRangeBool r then .ok (.int resTy r) else .error "integer overflow (iadd)"
    | _, _ => .error "type error in iadd.chk"
  | .isub, [a, b] =>
    match a.asIntVal?, b.asIntVal? with
    | some x, some y =>
      let r := x - y
      if resTy.inRangeBool r then .ok (.int resTy r) else .error "integer overflow (isub)"
    | _, _ => .error "type error in isub.chk"
  | .imul, [a, b] =>
    match a.asIntVal?, b.asIntVal? with
    | some x, some y =>
      let r := x * y
      if resTy.inRangeBool r then .ok (.int resTy r) else .error "integer overflow (imul)"
    | _, _ => .error "type error in imul.chk"
  | .uadd, [a, b] =>
    match a.asIntVal?, b.asIntVal? with
    | some x, some y =>
      let r := x + y
      if resTy.inRangeBool r then .ok (.int resTy r) else .error "unsigned overflow (uadd)"
    | _, _ => .error "type error in uadd.chk"
  | .usub, [a, b] =>
    match a.asIntVal?, b.asIntVal? with
    | some x, some y =>
      let r := x - y
      if resTy.inRangeBool r then .ok (.int resTy r) else .error "unsigned underflow (usub)"
    | _, _ => .error "type error in usub.chk"
  | .umul, [a, b] =>
    match a.asIntVal?, b.asIntVal? with
    | some x, some y =>
      let r := x * y
      if resTy.inRangeBool r then .ok (.int resTy r) else .error "unsigned overflow (umul)"
    | _, _ => .error "type error in umul.chk"
  | .sdiv, [a, b] =>
    match a.asIntVal?, b.asIntVal? with
    | some x, some y =>
      if y == 0 then .error "division by zero (sdiv)"
      else if x == resTy.intMin && y == -1 then .error "division overflow (INT_MIN / -1)"
      else .ok (.int resTy (truncDiv x y))
    | _, _ => .error "type error in sdiv.chk"
  | .srem, [a, b] =>
    match a.asIntVal?, b.asIntVal? with
    | some x, some y =>
      if y == 0 then .error "remainder by zero (srem)"
      else if y == -1 then .ok (.int resTy 0)
      else .ok (.int resTy (truncRem x y))
    | _, _ => .error "type error in srem.chk"
  | .udiv, [a, b] =>
    match a.asIntVal?, b.asIntVal? with
    | some x, some y =>
      if y == 0 then .error "division by zero (udiv)"
      else
        let ux := MirTyKind.toU64 x
        let uy := MirTyKind.toU64 y
        .ok (.int resTy (MirTyKind.ofU64 resTy (ux / uy)))
    | _, _ => .error "type error in udiv.chk"
  | .urem, [a, b] =>
    match a.asIntVal?, b.asIntVal? with
    | some x, some y =>
      if y == 0 then .error "remainder by zero (urem)"
      else
        let ux := MirTyKind.toU64 x
        let uy := MirTyKind.toU64 y
        .ok (.int resTy (MirTyKind.ofU64 resTy (ux % uy)))
    | _, _ => .error "type error in urem.chk"
  | .narrow, [a] =>
    match a.asIntVal? with
    | some x =>
      if resTy.inRangeBool x then .ok (.int resTy x) else .error "integer range overflow (narrow)"
    | none => .error "type error in narrow.chk"
  | .bounds, [idx, len] =>
    match idx.asIntVal?, len.asIntVal? with
    | some i, some n =>
      if 0 ≤ i ∧ i < n then .ok (.int resTy i) else .error "index out of range (bounds)"
    | _, _ => .error "type error in bounds.chk"
  | _, _ => .error "arity mismatch in chk"

/-- Exact semantics of `MOP_Cmp` on scalar operands. -/
def evalCmpScalar (cc : MirCc) (a b : Val) : Option Bool :=
  match a, b with
  | .float _ x, .float _ y =>
    some <| match cc with
      | .eq => x == y | .ne => x != y
      | .lt => x < y  | .le => x ≤ y
      | .gt => x > y  | .ge => x ≥ y
      | _ => false
  | .bool x, .bool y =>
    let xi : Int := if x then 1 else 0
    let yi : Int := if y then 1 else 0
    some <| match cc with
      | .eq => x == y | .ne => x != y
      | .lt | .ult => xi < yi | .le | .ule => xi ≤ yi
      | .gt | .ugt => xi > yi | .ge | .uge => xi ≥ yi
  | .addr x, .addr y =>
    some <| match cc with
      | .eq => x == y | .ne => x != y
      | _ => false
  | .addr x, .int _ 0 | .int _ 0, .addr x =>
    some <| match cc with
      | .eq => x.isNull | .ne => !x.isNull
      | _ => false
  | _, _ =>
    match a.asIntVal?, b.asIntVal? with
    | some x, some y =>
      let ux := MirTyKind.toU64 x
      let uy := MirTyKind.toU64 y
      some <| match cc with
        | .eq => x == y | .ne => x != y
        | .lt => x < y  | .le => x ≤ y
        | .gt => x > y  | .ge => x ≥ y
        | .ult => ux < uy | .ule => ux ≤ uy
        | .ugt => ux > uy | .uge => ux ≥ uy
    | _, _ =>
      match cc with
      | .eq => some (a == b)
      | .ne => some (!(a == b))
      | _ => none

/-- Exact semantics of `MOP_Cmp` on scalars and SIMD vectors. -/
def evalCmp (cc : MirCc) (a b : Val) : Option Val :=
  match a, b with
  | .vec _ xs, .vec _ ys =>
    let pairs := xs.zip ys
    let ms := pairs.filterMap (fun (x, y) => (evalCmpScalar cc x y).map Val.bool)
    if ms.length == pairs.length then some (.vec .bool ms) else none
  | _, _ => (evalCmpScalar cc a b).map Val.bool

/-- Exact semantics of `MOP_Unary` (all 10 ops). -/
def evalUnary (kind : MirUnary) (resTy : MirTyKind) (a : Val) : Option Val :=
  match kind, a with
  | .not, .bool b => some (.bool (!b))
  | .not, .int ty x => some (.int ty (MirTyKind.ofU64 ty (~~~(MirTyKind.toU64 x))))
  | .neg, .float is32 x => some (.float is32 (-x))
  | .neg, .int ty x => some (.int ty (ty.wrap (-x)))
  | .sqrt, .float is32 x => some (.float is32 (Float.sqrt x))
  | .abs, .float is32 x => some (.float is32 (Float.abs x))
  | .abs, .int ty x => some (.int ty (ty.wrap (Int.natAbs x)))
  | .floor, .float is32 x => some (.float is32 (Float.floor x))
  | .ceil, .float is32 x => some (.float is32 (Float.ceil x))
  | .trunc, .float is32 x =>
    let t := if x < 0.0 then Float.ceil x else Float.floor x
    some (.float is32 t)
  | .clz, .int _ x => some (.int resTy (Int.ofNat (clz64 (MirTyKind.toU64 x))))
  | .ctz, .int _ x => some (.int resTy (Int.ofNat (ctz64 (MirTyKind.toU64 x))))
  | .popcnt, .int _ x => some (.int resTy (Int.ofNat (popcnt64 (MirTyKind.toU64 x))))
  | _, _ => none

/-- Exact semantics of `MOP_Conv` (all 9 `MirCast` sub-kinds plus `plain`). -/
def evalConv (kind : MirCast) (_srcTy dstTy : MirTyKind) (a : Val) : Option Val :=
  match kind with
  | .plain =>
    if dstTy.isInt then
      match a.asIntVal? with
      | some x => some (.int dstTy (dstTy.wrap x))
      | none =>
        match a with
        | .addr .null => some (.int dstTy 0)
        | _ => some a
    else if dstTy.isFloat then
      match a with
      | .float _ x => some (.float (dstTy == .float32) x)
      | _ => some a
    else if dstTy == .ptr || dstTy == .ref then
      match a with
      | .addr p => some (.addr p)
      | .int _ 0 => some (.addr .null)
      | _ => some a
    else some a
  | .i2f =>
    match a.asIntVal? with
    | some x =>
      let f : Float := if x < 0 then -(Float.ofNat x.natAbs) else Float.ofNat x.natAbs
      some (.float (dstTy == .float32) f)
    | none => none
  | .u2f =>
    match a.asIntVal? with
    | some x => some (.float (dstTy == .float32) (Float.ofNat (MirTyKind.toU64 x).toNat))
    | none => none
  | .b2i =>
    match a with
    | .bool b => some (.int dstTy (if b then 1 else 0))
    | _ => none
  | .narrowOpt =>
    match a.asIntVal? with
    | some x =>
      if dstTy.inRangeBool x then some (.alt 0 1 [.int dstTy x]) else some (.alt 0 0 [])
    | none => none
  | .f2iOpt =>
    match a with
    | .float _ x =>
      if x.isNaN || x.isInf then some (.alt 0 0 [])
      else
        let n : Int := if x < 0.0 then -(Int.ofNat (-x).toUInt64.toNat) else Int.ofNat x.toUInt64.toNat
        some (.alt 0 1 [.int .int n])
    | _ => none
  | .fbits =>
    match a with
    | .float _ x => some (.int .int (Int.ofNat x.toBits.toNat))
    | _ => none
  | .bitsf =>
    match a.asIntVal? with
    | some x => some (.float (dstTy == .float32) (Float.ofBits (MirTyKind.toU64 x)))
    | none => none
  | .altPlain | .altBorrow => some a

/-- Exact semantics of `MOP_Leaf` (all 4 `MirWord` projections: `len`, `cap`, `data`, `table`). -/
def evalLeaf (word : MirWord) (a : Val) (m : Mem) : Option (Val × Mem) :=
  match a with
  | .str bs =>
    match word with
    | .len => some (.int .int (Int.ofNat bs.length), m)
    | .cap => some (.int .int (Int.ofNat bs.length), m)
    | .data =>
      let (addr, m') := m.allocSlot (.str bs) bs.length
      some (.addr addr, m')
    | .table => some (.addr .null, m)
  | .array elems =>
    match word with
    | .len => some (.int .int (Int.ofNat elems.length), m)
    | .cap => some (.int .int (Int.ofNat elems.length), m)
    | .data =>
      let (addr, m') := m.allocSlot (.array elems) elems.length
      some (.addr addr, m')
    | .table => some (.addr .null, m)
  | .iface vid payload =>
    match word with
    | .data => some (payload, m)
    | .table => some (.int .int (Int.ofNat vid), m)
    | _ => none
  | .record _ fs =>
    -- Matches `mir_word_leaf` in `src/compiler/mir/mir_layout.h`:
    -- data=0 (MIR_IFACE_DATA_LEAF), len=1 (MIR_LIST_LEN_LEAF), cap=2 (MIR_LIST_CAP_LEAF), table=1 (MIR_IFACE_TABLE_LEAF).
    match word with
    | .data => some (fs[0]?.getD (.addr .null), m)
    | .len => some (fs[1]?.getD (.int .int 0), m)
    | .cap => some (fs[2]?.getD (.int .int 0), m)
    | .table => some (fs[1]?.getD (.addr .null), m)
  | .obj _ _ data =>
    match word with
    | .data => some (data[0]?.getD (.addr .null), m)
    | .len => some (data[1]?.getD (.int .int 0), m)
    | .cap => some (data[2]?.getD (.int .int 0), m)
    | .table => some (data[1]?.getD (.addr .null), m)
  | _ => none

/-- Exact semantics of `MOP_Select` (scalar Bool or vector mask). -/
def evalSelect (cond tVal fVal : Val) : Option Val :=
  match cond, tVal, fVal with
  | .bool b, tv, fv => some (if b then tv else fv)
  | .vec _ mask, .vec lt ts, .vec _ fs =>
    let rec go : List Val → List Val → List Val → List Val
      | .bool b :: ms, t :: tRest, f :: fRest => (if b then t else f) :: go ms tRest fRest
      | _, _, _ => []
    some (.vec lt (go mask ts fs))
  | _, _, _ => none

private def vecInterleave : List Val → List Val → List Val
  | x :: xr, y :: yr => x :: y :: vecInterleave xr yr
  | _, _ => []

/-- Exact semantics of `MOP_Vec` (all 11 SIMD operations). -/
def evalVec (kind : MirVec) (rot : Int) (lanes : Nat) (args : List Val) : Option Val :=
  match kind, args with
  | .splat, [x] =>
    let lt := match x with
      | .int ty _ => ty | .bool _ => .bool | .float is32 _ => if is32 then .float32 else .float
      | _ => .int
    some (.vec lt (List.replicate lanes x))
  | .lane, [.vec _ xs, idx] =>
    match idx.asIntVal? with
    | some i => if 0 ≤ i then xs[i.toNat]? else none
    | none => none
  | .rot, [.vec lt xs] =>
    let n := xs.length
    if n == 0 then some (.vec lt [])
    else
      let k := ((rot % Int.ofNat n) + Int.ofNat n).toNat % n
      some (.vec lt (xs.drop k ++ xs.take k))
  | .reverse, [.vec lt xs] => some (.vec lt xs.reverse)
  | .zipLo, [.vec lt xs, .vec _ ys] =>
    let half := xs.length / 2
    some (.vec lt (vecInterleave (xs.take half) (ys.take half)))
  | .zipHi, [.vec lt xs, .vec _ ys] =>
    let half := xs.length / 2
    some (.vec lt (vecInterleave (xs.drop half) (ys.drop half)))
  | .even, [.vec lt xs, .vec _ ys] =>
    let evens (l : List Val) := (l.zipIdx.filter (fun p => p.2 % 2 == 0)).map Prod.fst
    some (.vec lt (evens xs ++ evens ys))
  | .odd, [.vec lt xs, .vec _ ys] =>
    let odds (l : List Val) := (l.zipIdx.filter (fun p => p.2 % 2 == 1)).map Prod.fst
    some (.vec lt (odds xs ++ odds ys))
  | .any, [.vec _ xs] =>
    some (.bool (xs.any (fun v => v.asBool? == some true)))
  | .all, [.vec _ xs] =>
    some (.bool (xs.all (fun v => v.asBool? == some true)))
  | .mask, [.vec _ xs] =>
    let bits := xs.zipIdx.foldl (fun acc (v, i) =>
      if v.asBool? == some true then acc + ((1 : Int) <<< i) else acc) (0 : Int)
    some (.int .int bits)
  | _, _ => none

end Manuscript
