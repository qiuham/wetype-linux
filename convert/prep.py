# 把 x86-64 Mach-O 切片转成平铺的元数据
import struct,sys,collections,bisect
import os
exec(open(os.path.join(os.path.dirname(os.path.abspath(__file__)),'macho.py')).read())
s=open('engine.x64','rb').read(); r=info(s); SEG=r['segs']; dy=r['dyld']
def uleb(p,signed=False):
    v=k=0
    while 1:
        b=s[p];p+=1;v|=(b&127)<<k;k+=7
        if b<128: return (v-(1<<k) if signed and b&64 else v),p
def sleb(p): return uleb(p,True)
M64=(1<<64)-1
def rebases():
    p,e=dy[0],dy[0]+dy[1];a=0
    while p<e:
        b=s[p];p+=1;op,i=b&0xf0,b&15
        if op==0: break
        elif op==0x10: pass
        elif op==0x20: u,p=uleb(p);a=SEG[i][1]+u
        elif op==0x30: u,p=uleb(p);a=(a+u)&M64
        elif op==0x40: a+=i*8
        elif op==0x50:
            for _ in range(i): yield a;a+=8
        elif op==0x60:
            n,p=uleb(p)
            for _ in range(n): yield a;a+=8
        elif op==0x70: u,p=uleb(p);yield a;a=(a+8+u)&M64
        elif op==0x80:
            n,p=uleb(p);u,p=uleb(p)
            for _ in range(n): yield a;a=(a+8+u)&M64
def binds(off,size,lazy=False):
    p,e=off,off+size;a=0;nm='';ad=0
    while p<e:
        b=s[p];p+=1;op,i=b&0xf0,b&15
        if op==0:
            if lazy: continue
            break
        elif op==0x20: _,p=uleb(p)
        elif op==0x40: q=s.index(b'\0',p);nm=s[p:q].decode();p=q+1
        elif op==0x60: ad,p=sleb(p)
        elif op==0x70: u,p=uleb(p);a=SEG[i][1]+u
        elif op==0x80: u,p=uleb(p);a=(a+u)&M64
        elif op==0x90: yield a,nm,ad;a+=8
        elif op==0xa0: u,p=uleb(p);yield a,nm,ad;a=(a+8+u)&M64
        elif op==0xb0: yield a,nm,ad;a+=8+i*8
        elif op==0xc0:
            n,p=uleb(p);u,p=uleb(p)
            for _ in range(n): yield a,nm,ad;a=(a+8+u)&M64
RB=list(rebases()); B=list(binds(dy[2],dy[3])); WB=list(binds(dy[4],dy[5])); LB=list(binds(dy[6],dy[7],True))
defs=sorted((v,n) for n,t,sc,d,v in r['syms'] if t&0xe==0xe); va=[x[0] for x in defs]
def at(a): i=bisect.bisect_right(va,a)-1; return defs[i][1] if i>=0 else '?'
def off(a):   # 地址 -> 文件位置；不在文件里的返回 None
    for g in SEG[1:]:
        if g[1]<=a<g[1]+g[4]: return g[3]+a-g[1]
def rd(a): return None if (o:=off(a)) is None else struct.unpack_from('<Q',s,o)[0]
sec=r['sects']['__DATA_CONST,__mod_init_func']; INIT=[rd(sec[0]+8*i) for i in range(sec[1]//8)]
