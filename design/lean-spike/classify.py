"""Classifies every MIR op and the stdlib functions seen in the corpus by how faithfully Lean can carry them.
E exact (a Lean definition equals the op), X erased (ownership/cleanup; no value semantics, only leaks and unwinding),
A approximated (a model that can differ from the machine), N not modeled (the function cannot be exported)."""
import re, sys, collections, glob
ops_def = open('/home/user/manuscript/src/compiler/mir/mir_ops.def').read()
OPS = re.findall(r'^MIR_OP\(\w+, "([^"]+)"', ops_def, re.M)
E = set("""iconst bconst void str bytes undef iadd isub imul ineg fault.site iadd.chk isub.chk imul.chk uadd.chk usub.chk
umul.chk ineg.chk sdiv.chk srem.chk udiv.chk urem.chk sdiv srem narrow.chk bounds.chk conv inarrow.opt and or xor shl sshr
ushr rotl rotr umulhi clz ctz popcnt not icmp select b2i type.new type.get type.set alt.new alt.view alt.plain alt.borrow
alt.tag alt.get alt.unbox alt.take list.new list.lit const.view list.len list.get list.get.u list.take list.set.u list.push
list.droplast list.push.u str.bytes closure.new closure.cap call""".split())
X = set("""alt.release type.release free list.release clone drop drop.if move.out forget iface.destroy list.cap list.grow
depth.enter stack.near scope.begin scope.own scope.end scope.disown scope.unpin scope.mark slot load take store put""".split())
A = set("""fcmp fconst fadd fsub fmul fdiv fneg fsqrt fabs ffloor fceil ftrunc i2f u2f f.bits bits.f f2i.opt iface.new
iface.borrow iface.own iface.data iface.is iface.tag call.method""".split())
# M: exact only under a store model. A `var` place is a `ptr`; single ownership means no aliasing, so `load`, `store`,
# `ptr.field` and `list.addr` become state-passing or lenses. Not in the spike; counted separately.
M = set("ptr.field load store take put list.addr list.addr.u".split())
X -= {"slot", "load", "take", "store", "put"}; X |= {"slot"}
N = set(OPS) - E - X - A - M      # str.data mem.copy array.* list.addr* ptr.* typedesc shape func.addr call.ind call.rt iface.table closure.cap_addr
cls = {o: ('E' if o in E else 'X' if o in X else 'A' if o in A else 'M' if o in M else 'N') for o in OPS}
print("MIR ops:", len(OPS)); c = collections.Counter(cls.values())
print({k: c[k] for k in 'EXAMN'})
for k in 'EXAMN': print(k, ' '.join(o for o in OPS if cls[o]==k))
KIND = {'void':'E','bool':'E','int':'E','int8':'E','int16':'E','int32':'E','uint8':'E','uint16':'E','uint32':'E','uint64':'E',
        'str':'E','bytes':'E','record':'E','alt':'E','list':'E','fn':'E','float':'A','float32':'A','iface':'A','obj':'N','ptr':'M','array':'N'}
RT_X = {'msrt_unwinding','msrt_unwinding_pause','msrt_unwinding_resume'}   # cancellation checks: erased
rank = {'E':0,'X':0,'M':1,'A':2,'N':3}
fn = {}
for l in open('/tmp/cov/uses.txt'):
    m = re.match(r'-- uses (.*?) \| (.*?) \| (.*?) \| ?(.*)', l.strip())
    if not m: continue
    name, ops, kinds, rest = m.groups()
    d = fn.setdefault(name, {'ops':set(),'kinds':set(),'calls':set(),'rt':set()})
    d['ops'] |= set(ops.split()); d['kinds'] |= set(kinds.split())
    for t in rest.split():
        if t.startswith('->'): d['calls'].add(t[2:])
        elif t.startswith('rt:'): d['rt'].add(t[3:])
def local(d):
    w = 'E'; why = set()
    for o in d['ops']:
        k = cls.get(o, 'N')
        if o == 'call.rt': continue
        if rank[k] > rank[w]: w = k
        if k in 'AMN': why.add(o)
    for k in d['kinds']:
        kk = KIND.get(k, 'N')
        if rank[kk] > rank[w]: w = kk
        if kk in 'AMN': why.add('type:'+k)
    for r in d['rt']:
        if r not in RT_X:
            w = 'N'
            why.add('rt')
    return w, why
loc = {n: local(d) for n, d in fn.items()}
# transitive: a callee that is unseen (not in corpus) counts as unknown -> N
memo = {}
def trans(n, stack=()):
    if n in memo: return memo[n]
    if n in stack: return 'E'
    if n not in loc: return 'N'
    w = loc[n][0]
    for c in fn[n]['calls']:
        cw = trans(c, stack+(n,))
        if rank[cw] > rank[w]: w = cw
    memo[n] = w; return w
tot = len(fn)
lc = collections.Counter(w for w,_ in loc.values())
for c_ in 'EAMN': lc.setdefault(c_,0)
tc = collections.Counter(trans(n) for n in fn)
print("\nstdlib functions seen in corpus:", tot)
print("local worst class :", {k: lc[k] for k in 'EMAN'})
print("  exact today (spike model): %.1f%%   with a store model for var places: %.1f%%" % (100*lc['E']/tot, 100*(lc['E']+lc['M'])/tot))
print("transitive         :", {k: tc[k] for k in 'EMAN'})
print("  exact today: %.1f%%   with store model: %.1f%%" % (100*tc['E']/tot, 100*(tc['E']+tc['M'])/tot))
why = collections.Counter()
for n,(w,ws) in loc.items():
    if w=='N':
        for x in ws:
            if cls.get(x,'N')=='N' or x in ('rt',) or x.startswith('type:'): why[x]+=1
print("\nwhat blocks (functions blocked per cause, a function may count several):")
for k,v in why.most_common(25): print(f"  {v:5d} {k}")
