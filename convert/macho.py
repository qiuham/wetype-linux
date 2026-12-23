# 读 Mach-O 的段、节、符号表和 dyld 信息
import struct
def info(s):
    n=struct.unpack_from('<I',s,16)[0];o=32;r={'segs':[],'sects':{},'syms':[]}
    for _ in range(n):
        c,z=struct.unpack_from('<II',s,o)
        if c==2: so,ns,sto,_=struct.unpack_from('<4I',s,o+8)
        if c in(0x22,0x80000022): r['dyld']=struct.unpack_from('<10I',s,o+8)
        if c==0x19:
            nm=s[o+8:o+24].rstrip(b'\0').decode();va,vs,fo,fs=struct.unpack_from('<4Q',s,o+24);r['segs'].append((nm,va,vs,fo,fs))
            for k in range(struct.unpack_from('<I',s,o+64)[0]):
                p=o+72+80*k;r['sects'][s[p+16:p+32].rstrip(b'\0').decode()+','+s[p:p+16].rstrip(b'\0').decode()]=struct.unpack_from('<QQI',s,p+32)
        o+=z
    for i in range(ns):
        x,t,sc,d,v=struct.unpack_from('<IBBHQ',s,so+16*i)
        if not t&0xe0: r['syms'].append((s[sto+x:s.index(b'\0',sto+x)].decode('latin1'),t,sc,d,v))
    return r
