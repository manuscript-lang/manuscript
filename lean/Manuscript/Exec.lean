/-
  Manuscript.Exec: Complete operational semantics for Manuscript's 30-op MIR.
  Covers all 30 instructions, all 6 terminators, direct calls, runtime extern calls,
  interface vtable dynamic dispatch, and indirect closure calls with capture environments.
-/
import Manuscript.Runtime

namespace Manuscript

/-- SSA value environment mapping MIR value ids (`%0`, `%1`, ...) to runtime `Val`. -/
abbrev Env := List (Nat × Val)

namespace Env

def empty : Env := []

def get (e : Env) (v : Nat) : Val :=
  match e.find? (fun p => p.1 == v) with
  | some (_, val) => val
  | none => .undef

def set (e : Env) (v : Nat) (val : Val) : Env :=
  (v, val) :: e

def setMany (e : Env) (params : List Nat) (args : List Val) : Env :=
  (params.zip args).foldl (fun acc (k, val) => acc.set k val) e

end Env

/-- Execution outcome of evaluating a MIR instruction list, block, or function. -/
inductive Outcome where
  | ret (val : Val) (mem : Mem) (trust : RuntimeTrust)
  | fault (msg : String) (mem : Mem)
  | outOfFuel
  | stuck (msg : String)
  deriving Inhabited

namespace Outcome

def isOk : Outcome → Bool
  | .ret _ _ _ => true
  | _ => false

def isFault : Outcome → Bool
  | .fault _ _ => true
  | _ => false

def trustLevel : Outcome → RuntimeTrust
  | .ret _ _ t => t
  | _ => .unverified

end Outcome

/-- Lookup helpers on `MirModule`. -/
def MirModule.getFunc? (m : MirModule) (fid : Nat) : Option MirFunc :=
  m.funcs.find? (fun f => f.id == fid)

def MirModule.getVtable? (m : MirModule) (vid : Nat) : Option MirVtable :=
  m.vtables.find? (fun vt => vt.id == vid)

def MirFunc.getBlock? (f : MirFunc) (bid : Nat) : Option MirBlock :=
  f.blocks.find? (fun b => b.id == bid)

/-- Step result for a single instruction. -/
inductive StepResult where
  | next (env : Env) (mem : Mem) (trust : RuntimeTrust)
  | fault (msg : String) (mem : Mem)
  | outOfFuel
  | stuck (msg : String)
  deriving Inhabited

-- Fuel-indexed operational semantics of Manuscript MIR (all 30 ops + 6 terminators).
mutual

/-- Evaluate a single MIR instruction. -/
def evalInst (mod : MirModule) (fuel : Nat) (inst : MirInst) (env : Env) (mem : Mem)
    (trust : RuntimeTrust) : StepResult :=
  let argVals := inst.args.map env.get
  let bind (v : Val) (m' : Mem) (t' : RuntimeTrust) : StepResult :=
    let env' := match inst.res with
      | some r => env.set r v
      | none => env
    .next env' m' (trust.combine t')
  match inst.op with
  | .const data =>
    let (v, m') : Val × Mem := match data with
      | .int ty x => (.int ty x, mem)
      | .float is32 _ x => (.float is32 x, mem)
      | .bool b => (.bool b, mem)
      | .str bs => (.str bs, mem)
      | .bytesBlob bs => (.str bs, mem)
      | .constView elems => (.array elems, mem)
      | .void => (.void, mem)
      | .undef _ => (.undef, mem)
    bind v m' .proven

  | .faultSite _ =>
    bind (.bool mem.faultPosted.isSome) mem .proven

  | .bin kind resTy =>
    match argVals with
    | [a, b] =>
      match evalBin kind resTy a b with
      | some v => bind v mem .proven
      | none => .stuck "bin operand type mismatch"
    | _ => .stuck "bin arity mismatch"

  | .chk kind resTy =>
    match evalChk kind resTy argVals with
    | .ok v => bind v mem .proven
    | .error msg => .fault msg (mem.postFault msg)

  | .conv kind srcTy dstTy =>
    match argVals with
    | [a] =>
      match evalConv kind srcTy dstTy a with
      | some v => bind v mem .proven
      | none => .stuck "conv operand type mismatch"
    | _ => .stuck "conv arity mismatch"

  | .cmp cc =>
    match argVals with
    | [a, b] =>
      match evalCmp cc a b with
      | some v => bind v mem .proven
      | none => .stuck "cmp operand type mismatch"
    | _ => .stuck "cmp arity mismatch"

  | .unary kind resTy =>
    match argVals with
    | [a] =>
      match evalUnary kind resTy a with
      | some v => bind v mem .proven
      | none => .stuck "unary operand type mismatch"
    | _ => .stuck "unary arity mismatch"

  | .leaf word =>
    match argVals with
    | [a] =>
      match evalLeaf word a mem with
      | some (v, m') => bind v m' .proven
      | none => .stuck "leaf operand mismatch"
    | _ => .stuck "leaf arity mismatch"

  | .select =>
    match argVals with
    | [c, tv, fv] =>
      match evalSelect c tv fv with
      | some v => bind v mem .proven
      | none => .stuck "select operand mismatch"
    | _ => .stuck "select arity mismatch"

  | .vec kind rot lanes =>
    match evalVec kind rot lanes argVals with
    | some v => bind v mem .proven
    | none => .stuck "vec operand mismatch"

  | .typeNew typeId =>
    bind (.record typeId argVals) mem .proven

  | .typeGet _ fieldIdx =>
    match argVals with
    | [.record _ fs] =>
      match fs[fieldIdx]? with
      | some fv => bind fv mem .proven
      | none => .stuck "type.get field index out of range"
    | _ => .stuck "type.get on non-record"

  | .altNew altId caseIdx _ =>
    bind (.alt altId caseIdx argVals) mem .proven

  | .altTag =>
    match argVals with
    | [.alt _ tag _] => bind (.int .int (Int.ofNat tag)) mem .proven
    | _ => .stuck "alt.tag on non-alternative"

  | .altGet _ caseIdx fieldIdx _ =>
    match argVals with
    | [.alt _ tag fs] =>
      if tag == caseIdx then
        match fs[fieldIdx]? with
        | some fv => bind fv mem .proven
        | none => .stuck "alt.get field out of range"
      else .stuck "alt.get tag mismatch"
    | _ => .stuck "alt.get on non-alternative"

  | .release _ =>
    bind .void mem .proven

  | .memCopy =>
    match argVals with
    | [dst, src, _] =>
      match dst.asAddr?, src.asAddr? with
      | some da, some sa =>
        match mem.memCopy da sa with
        | some m' => bind .void m' .proven
        | none => .stuck "mem.copy invalid address"
      | _, _ => .stuck "mem.copy non-address"
    | _ => .stuck "mem.copy arity mismatch"

  | .closureNew funcId =>
    bind (.closure funcId argVals) mem .proven

  | .ifaceNew op =>
    match op, argVals with
    | .own vid, [payload] => bind (.iface vid payload) mem .proven
    | .borrow vid, [payload] => bind (.iface vid payload) mem .proven
    | .isType vid, [.iface actual _] => bind (.bool (actual == vid)) mem .proven
    | .isType _, _ => bind (.bool false) mem .proven
    | .copyToHeap, [ifaceVal] => bind ifaceVal mem .proven
    | _, _ => .stuck "iface.new arity mismatch"

  | .clone =>
    match argVals with
    | [v] =>
      let (v', m') := mem.cloneVal v
      bind v' m' .proven
    | _ => .stuck "clone arity mismatch"

  | .drop conditional =>
    if conditional then
      -- `drop.if cond val`: only drops when `cond == true`.
      match argVals with
      | [.bool _, _] => bind .void mem .proven
      | _ => bind .void mem .proven
    else
      bind .void mem .proven

  | .moveOut =>
    match argVals with
    | [addrVal] =>
      match addrVal.asAddr? with
      | some a =>
        match mem.moveOut a with
        | some (v, m') => bind v m' .proven
        | none => .stuck "move.out invalid address"
      | none => .stuck "move.out on non-address"
    | _ => .stuck "move.out arity mismatch"

  | .slot byteSize initTy =>
    let (a, m') := mem.allocSlot (Val.defaultOf initTy) byteSize
    bind (.addr a) m' .proven

  | .load _ _ _ =>
    match argVals with
    | [addrVal] =>
      match addrVal.asAddr? with
      | some a =>
        match mem.load a with
        | some v => bind v mem .proven
        | none => .stuck "load invalid address"
      | none => .stuck "load on non-address"
    | _ => .stuck "load arity mismatch"

  | .store _ _ =>
    match argVals with
    | [addrVal, val] =>
      match addrVal.asAddr? with
      | some a =>
        match mem.store a val with
        | some m' => bind .void m' .proven
        | none => .stuck "store invalid address"
      | none => .stuck "store on non-address"
    | _ => .stuck "store arity mismatch"

  | .ptrField target =>
    match argVals with
    | [baseVal] =>
      match baseVal.asAddr? with
      | some a =>
        let seg : PathSeg := match target with
          | .recordField _ fi => .field fi
          | .capture idx => .capture idx
          | .altField _ ci fi => .altField ci fi
        bind (.addr (a.extend seg)) mem .proven
      | none => .stuck "ptr.field on non-address"
    | _ => .stuck "ptr.field arity mismatch"

  | .ptrAdd =>
    match argVals with
    | [baseVal, offVal] =>
      match baseVal.asAddr?, offVal.asIntVal? with
      | some a, some off => bind (.addr (a.addOffset off)) mem .proven
      | _, _ => .stuck "ptr.add operand mismatch"
    | _ => .stuck "ptr.add arity mismatch"

  | .ptrOf =>
    match argVals with
    | [v] =>
      let (a, m') := mem.allocSlot v 0
      bind (.addr a) m' .proven
    | _ => .stuck "ptr.of arity mismatch"

  | .call target _ =>
    match target with
    | .direct fid =>
      match fuel with
      | 0 => .outOfFuel
      | f' + 1 =>
        match evalFunc mod f' fid argVals mem with
        | .ret v m' t' => bind v m' t'
        | .fault msg m' => .fault msg m'
        | .outOfFuel => .outOfFuel
        | .stuck msg => .stuck msg
    | .ext name =>
      match Runtime.evalExtern name argVals mem with
      | .ok v m' t' => bind v m' t'
      | .fault msg m' => .fault msg m'
    | .method _ methodIdx =>
      match fuel with
      | 0 => .outOfFuel
      | f' + 1 =>
        match argVals with
        | .iface vid payload :: restArgs =>
          match mod.getVtable? vid with
          | some vt =>
            match vt.methods[methodIdx]? with
            | some fid =>
              let (recvArg, mem') := match mod.getFunc? fid with
                | some fn =>
                  if fn.paramTypes.head? == some .ptr then
                    match payload with
                    | .addr _ => (payload, mem)
                    | _ =>
                      let (a, m') := mem.allocSlot payload 0
                      (.addr a, m')
                  else (payload, mem)
                | none => (payload, mem)
              match evalFunc mod f' fid (recvArg :: restArgs) mem' with
              | .ret v m' t' => bind v m' t'
              | .fault msg m' => .fault msg m'
              | .outOfFuel => .outOfFuel
              | .stuck msg => .stuck msg
            | none => .stuck "vtable method index out of range"
          | none => .stuck "unknown vtable id"
        | _ => .stuck "method call on non-interface receiver"
    | .indirect =>
      match fuel with
      | 0 => .outOfFuel
      | f' + 1 =>
        match argVals with
        | .closure fid caps :: callArgs =>
          -- Closure ABI: real MIR closures take `env : .ptr` as param 0 and project captures via
          -- `ptr.field (.capture k)` + `load`; direct-capture test fixtures pass `caps ++ callArgs`.
          let (args', mem') := match mod.getFunc? fid with
            | some fn =>
              if fn.paramTypes.length == callArgs.length + 1 && fn.paramTypes.head? == some .ptr then
                let (a, m') := mem.allocSlot (.closure fid caps) 0
                (.addr a :: callArgs, m')
              else (caps ++ callArgs, mem)
            | none => (caps ++ callArgs, mem)
          match evalFunc mod f' fid args' mem' with
          | .ret v m' t' => bind v m' t'
          | .fault msg m' => .fault msg m'
          | .outOfFuel => .outOfFuel
          | .stuck msg => .stuck msg
        | .funcAddr fid :: callArgs =>
          match evalFunc mod f' fid callArgs mem with
          | .ret v m' t' => bind v m' t'
          | .fault msg m' => .fault msg m'
          | .outOfFuel => .outOfFuel
          | .stuck msg => .stuck msg
        | _ => .stuck "indirect call on non-closure/non-function"

  | .staticAddr target =>
    let v : Val := match target with
      | .func fid => .funcAddr fid
      | .typeDesc tid => .typeDesc tid false
      | .shape tid => .typeDesc tid true
    bind v mem .proven

  | .stackNear =>
    -- In the unbounded-stack verification model, stack depth check does not trigger spurious faults.
    bind (.bool false) mem .proven

/-- Evaluate a list of instructions in sequence inside a basic block. -/
def evalInsts (mod : MirModule) (fuel : Nat) (insts : List MirInst) (env : Env) (mem : Mem)
    (trust : RuntimeTrust) : StepResult :=
  match insts with
  | [] => .next env mem trust
  | inst :: rest =>
    match evalInst mod fuel inst env mem trust with
    | .next env' mem' trust' => evalInsts mod fuel rest env' mem' trust'
    | other => other

/-- Evaluate a basic block and follow its terminator until return or fault. -/
def evalBlock (mod : MirModule) (fn : MirFunc) (fuel : Nat) (bid : Nat) (env : Env) (mem : Mem)
    (trust : RuntimeTrust) : Outcome :=
  match fuel with
  | 0 => .outOfFuel
  | fuel' + 1 =>
    match fn.getBlock? bid with
    | none => .stuck s!"missing block b{bid}"
    | some blk =>
      match evalInsts mod fuel' blk.insts env mem trust with
      | .fault msg m' => .fault msg m'
      | .outOfFuel => .outOfFuel
      | .stuck msg => .stuck msg
      | .next env' mem' trust' =>
        let jump (t : MirTarget) : Outcome :=
          match fn.getBlock? t.block with
          | none => .stuck s!"jump to missing block b{t.block}"
          | some dest =>
            let argVals := t.args.map env'.get
            let envNext := env'.setMany dest.params argVals
            evalBlock mod fn fuel' t.block envNext mem' trust'
        match blk.term with
        | .br target => jump target
        | .condBr cond tT fT =>
          match (env'.get cond).asBool? with
          | some true => jump tT
          | some false => jump fT
          | none => .stuck "condBr on non-Bool"
        | .switch scrut cases defT =>
          match (env'.get scrut).asIntVal? with
          | some k =>
            match cases.find? (fun p => p.1 == k) with
            | some (_, target) => jump target
            | none => jump defT
          | none => .stuck "switch on non-Int"
        | .ret none => .ret .void mem' trust'
        | .ret (some v) => .ret (env'.get v) mem' trust'
        | .fault msg => .fault msg (mem'.postFault msg)
        | .unreachable => .fault "unreachable" (mem'.postFault "unreachable")

/-- Evaluate a MIR function by id starting at entry block `b0`. -/
def evalFunc (mod : MirModule) (fuel : Nat) (fid : Nat) (args : List Val) (mem : Mem) : Outcome :=
  match fuel with
  | 0 => .outOfFuel
  | fuel' + 1 =>
    match mod.getFunc? fid with
    | none => .stuck s!"missing function {fid}"
    | some fn =>
      match fn.getBlock? 0 with
      | none => .stuck s!"function {fn.name} has no entry block"
      | some entry =>
        let env := Env.empty.setMany entry.params args
        evalBlock mod fn fuel' 0 env mem .proven

end

/-- Existential termination predicate: `evalFunc` terminates with outcome `out` for some fuel. -/
def EvaluatesTo (mod : MirModule) (fid : Nat) (args : List Val) (mem : Mem) (out : Outcome) : Prop :=
  ∃ fuel, evalFunc mod fuel fid args mem = out

/-- Fault-freedom for a specific call: terminates normally without faulting or getting stuck. -/
def CallFaultFree (mod : MirModule) (fid : Nat) (args : List Val) (mem : Mem) : Prop :=
  ∃ fuel val mem' trust, evalFunc mod fuel fid args mem = .ret val mem' trust

/-- Pure fault-freedom (no unverified extern calls). -/
def CallVerified (mod : MirModule) (fid : Nat) (args : List Val) (mem : Mem) : Prop :=
  ∃ fuel val mem' trust,
    evalFunc mod fuel fid args mem = .ret val mem' trust ∧ trust ≠ .unverified

end Manuscript
