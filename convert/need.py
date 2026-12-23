import os
exec(open(os.path.join(os.path.dirname(os.path.abspath(__file__)),'prep.py')).read())
import re
_app=lambda n: n[0] in '+-' or n.startswith(('_$s','___swift','_swift_','_OUTLINED','_OBJC'))
def bounds():
    # 引擎 = 含 wxime_initialize 的那段连续 C++ 代码；相同函数会被链接器合并，所以一个地址的所有名字都属于界面才算边界
    g=collections.defaultdict(list)
    for v,n in defs: g[v].append(n)
    ks=sorted(g); app=[all(_app(n) for n in g[v]) for v in ks]
    i=j=bisect.bisect_left(ks,next(v for v,n in defs if n=='_wxime_initialize'))
    while not app[i-1]: i-=1
    while not app[j]: j+=1
    return ks[i],ks[j]
LO,HI=bounds()
slot={a:n for a,n,ad in B+LB}
for a,n,ad in WB: slot.setdefault(a,n)
st=r['sects']['__TEXT,__stubs']; stub={}
for i in range(st[1]//6):
    a=st[0]+6*i; o=a-0x100000000
    assert s[o:o+2]==b'\xff\x25'; t=a+6+struct.unpack_from('<i',s,o+2)[0]; stub[a]=slot.get(t)
use=set()   # 引擎代码直接用到的外部符号
code=s[LO-0x100000000:HI-0x100000000]
for m in re.finditer(rb'[\xe8\xe9]',code):
    i=m.start()
    if i+5<=len(code):
        t=LO+i+5+struct.unpack_from('<i',code,i+1)[0]
        if t in stub and stub[t]: use.add(stub[t])
for i in range(0,len(code)-7):
    if code[i] in(0x48,0x4c) and code[i+1] in(0x8b,0x3b,0x8d,0x03) and code[i+2]&0xc7==5:
        t=LO+i+7+struct.unpack_from('<i',code,i+3)[0]
        if t in slot: use.add(slot[t])
