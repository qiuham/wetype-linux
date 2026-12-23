# 从官方 Mac 程序里读出消息定义（GPBMessageFieldDescription 静态表），打印成 .proto 的样子。
# 用法：在引擎工作目录运行 protos.py 消息名...（会带上它们引用的消息）
import sys
import os
exec(open(os.path.join(os.path.dirname(os.path.abspath(__file__)),'need.py')).read())
TYPES='bool fixed32 sfixed32 float fixed64 sfixed64 double int32 int64 sint32 sint64 uint32 uint64 bytes string message group enum'.split()
def cs(a):
    o=off(a)
    if o is None: return None
    e=s.find(b'\0',o,o+100); t=s[o:e]
    return t.decode() if e>o and re.fullmatch(rb'[A-Za-z_][A-Za-z0-9_]*',t) else None
def val(a): return rd(a) or 0
def table(a):
    out=[]
    while len(out)<200:
        n=cs(val(a)); o=off(a)
        if not n: break
        num,_,_,fl,ty=struct.unpack_from('<IiIHB',s,o+16)
        if not 0<num<20000 or ty>=len(TYPES): break
        if out and num<=out[-1][0]: break   # 各消息的表首尾相接，每张表里编号递增
        sub=None
        if TYPES[ty]=='message': 
            b=slot.get(a+8); v=val(a+8); sub=(b if b else at(v) if v else '').split('_$_')[-1]
        out.append((num,n,TYPES[ty],bool(fl&2),sub)); a+=32
    return out
desc={re.match(r'\+\[(\w+) descriptor\]',n)[1]:v for v,n in defs if re.match(r'\+\[\w+ descriptor\]$',n)}
def fields(name):
    v=desc.get(name)
    if not v: return None
    e=va[bisect.bisect_right(va,v)]; o=v-0x100000000; best=[]
    for i in range(o,e-0x100000000-7):
        if s[i] in(0x48,0x4c) and s[i+1]==0x8d and s[i+2]&0xc7==5:
            t=table(0x100000000+i+7+struct.unpack_from('<i',s,i+3)[0])
            if len(t)>len(best): best=t
    return best
if __name__=='__main__':
    todo=sys.argv[1:]; seen=set()
    while todo:
        n=todo.pop(0)
        if n in seen: continue
        seen.add(n); f=fields(n)
        if f is None: print('// 没有定义: '+n); continue
        print('message %s {'%n)
        for num,name,ty,rep,sub in sorted(f):
            print('  %s%s %s = %d;'%('repeated ' if rep else '',sub if ty=='message' and sub else ty,name,num))
            if sub and sub in desc: todo.append(sub)
        print('}')
