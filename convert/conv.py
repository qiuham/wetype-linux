# macOS 引擎 (x86-64 Mach-O) -> Linux ELF .so 的汇编源 + 链接脚本。只在本机转换用户自己下载的官方文件。
import os
exec(open(os.path.join(os.path.dirname(os.path.abspath(__file__)),'need.py')).read())
BASE=0x100000000
T,DC,DA=[g for g in SEG if g[0] in('__TEXT','__DATA_CONST','__DATA')]
ENG=lambda a: LO<=a<HI
defaddr={n:v for n,t,sc,d,v in r['syms'] if t&0xe==0xe}
RT='tc/root/usr/lib/x86_64-linux-gnu/'
import math,subprocess
def nm(*a): return {l.split()[-1].split('@')[0] for l in subprocess.run(['tc/root/usr/bin/x86_64-linux-gnu-nm','--defined-only',*a],capture_output=True,text=True,check=True,env={'LD_LIBRARY_PATH':RT}).stdout.splitlines()}
HAVE=set().union(*(nm('-D',p) for p in (RT+'libc++.so.1.0',RT+'libc++abi.so.1.0',RT+'libunwind.so.1.0','/lib/x86_64-linux-gnu/libc.so.6','/lib/x86_64-linux-gnu/libm.so.6','/lib/x86_64-linux-gnu/libz.so.1')))
SHIM=nm('out/compat.o')   # 兼容层实现了哪些，看它编译出来的 dw_ 名字
missing=set()
def cname(n): return 'dw_'+re.sub(r'[^A-Za-z0-9_]','_',n[1:])
def okimp(n):
    if cname(n) in SHIM or n[1:] in HAVE: return True
    if n in use: missing.add(n)
    return False
# ---- 重定位：先收 rebase，再用 bind 覆盖
slots={a:('r',rd(a)-BASE) for a in RB}
unsup=set(); imps=set()
for a,n,ad in B+LB:
    if okimp(n): slots[a]=('s',n,ad); imps.add(n)
    else: slots[a]=('u',n); unsup.add(n)
nweak=0
for a,n,ad in WB:
    if n.startswith('__ZTI') and n[1:] in HAVE: slots[a]=('s',n,ad); imps.add(n); nweak+=1   # 与运行库合并类型信息（dyld 的 weak coalescing），否则跨库 catch 不匹配
    elif n in defaddr: slots[a]=('r',defaddr[n]+ad-BASE)
    elif a not in slots: slots[a]=('s',n,ad) if okimp(n) else ('u',n); nweak+=1
# ---- compact unwind -> eh_frame
ui=r['sects']['__TEXT,__unwind_info']; uo=ui[0]-BASE; U=struct.unpack_from('<7I',s,uo)
ver,ceo,cec,peo,pec,ixo,ixc=U; common=struct.unpack_from('<%dI'%cec,s,uo+ceo)
idx=[struct.unpack_from('<3I',s,uo+ixo+12*i) for i in range(ixc)]
lsda={}
for i in range(idx[0][2],idx[-1][2],8):
    f_,l_=struct.unpack_from('<2I',s,uo+i); lsda[f_]=l_
ents=[]
for i in range(ixc-1):
    fo,so_,_=idx[i]
    if not so_: continue
    p=uo+so_; k=struct.unpack_from('<I',s,p)[0]
    if k==2:
        eo,ec=struct.unpack_from('<HH',s,p+4)
        for j in range(ec): ents.append(struct.unpack_from('<2I',s,p+eo+8*j))
    else:
        eo,ec,co,cc=struct.unpack_from('<4H',s,p+4); loc=struct.unpack_from('<%dI'%cc,s,p+co)
        for j in range(ec):
            v=struct.unpack_from('<I',s,p+eo+4*j)[0]; e=v>>24
            ents.append((fo+(v&0xffffff), common[e] if e<cec else loc[e-cec]))
ents.append((idx[-1][0],0))
DR={1:3,2:12,3:13,4:14,5:15,6:6} # compact 寄存器号 -> DWARF
def perm(cnt,p):
    left=list(range(1,7)); out=[]
    for i in range(cnt):
        k,p=divmod(p,math.perm(5-i,cnt-i-1)); out.append(left.pop(k))
    return out
ehs=r['sects']['__TEXT,__eh_frame']; ehbase=ehs[0]-BASE
stat=collections.Counter()
def leb(v):
    o=b''
    while 1:
        b=v&127;v>>=7
        if v: o+=bytes([b|128])
        else: return o+bytes([b])
def cfi(fn,enc):
    m=(enc>>24)&15
    if m==1:
        off=(enc>>16)&0xff; rg=enc&0x7fff; o=b'\x0c'+leb(6)+leb(16)+bytes([0x80|6])+leb(2)
        for i in range(5):
            x=(rg>>(3*i))&7
            if x: o+=bytes([0x80|DR[x]])+leb(2+off-i)
        return o
    if m in(2,3):
        sz=((enc>>16)&0xff)*8; cnt=(enc>>10)&7; pm=enc&0x3ff
        if m==3:
            imm=struct.unpack_from('<I',s,fn+((enc>>16)&0xff))[0]; sz=imm+8*((enc>>13)&7)
        o=b'\x0e'+leb(sz); regs=perm(cnt,pm)
        for i,x in enumerate(regs): o+=bytes([0x80|DR[x]])+leb(1+cnt-i)
        return o
    if m==4:   # 直接搬原 FDE 的指令
        p=ehbase+(enc&0xffffff); ln=struct.unpack_from('<I',s,p)[0]; cie=p+4-struct.unpack_from('<I',s,p+4)[0]
        q=p+8+16; al,q=uleb(q); q+=al; ins=s[q:p+4+ln]
        q=cie+9; e=s.index(b'\0',q); aug=s[q:e]; q=e+1; _,q=uleb(q); _,q=sleb(q); _,q=uleb(q)
        if aug[:1]==b'z': al,q=uleb(q); q+=al
        cl=struct.unpack_from('<I',s,cie)[0]
        return s[q:cie+4+cl]+ins
    return None
L=[]; w=L.append
# 每个段整块放进来，要修正的地址用 .reloc 标出
w('.section .text.eng,"ax",@progbits\neng_text:\n.incbin "out/text.bin"')
# 打字引擎（wxime::network::Network）发业务请求的几处调用改成走我们的转发；官方联网函数本身不动，网络进程直接用
NET={defaddr[n]:n for n in ('_create_net_api_context','_destroy_net_api_context','_net_initialize','_net_start_task_with_option','_net_start_custom_host_ws_task_with_auth')}
nhook=0
for m in re.finditer(rb'\xe8',code):
    i=LO+m.start(); o=i-BASE
    if m.start()+5<=len(code) and i+5+struct.unpack_from('<i',s,o+1)[0] in NET and '5wxime7network7Network' in at(i):
        w('.reloc eng_text+%d, R_X86_64_PC32, dw%s-4'%(o+1,NET[i+5+struct.unpack_from('<i',s,o+1)[0]])); nhook+=1
if nhook<4: raise SystemExit('只找到 %d 处引擎联网调用，接口可能变了'%nhook)
print('联网调用转发',nhook)
open('out/text.bin','wb').write(s[:T[4]])
def data(sec,seg,flags):
    lab=sec[1:].replace('.','_')+'_start'; f='out/%s.bin'%lab
    open(f,'wb').write(s[seg[3]:seg[3]+seg[4]])
    w('.section %s,"%s",@progbits\n.balign 4096\n%s:\n.incbin "%s"'%(sec,flags,lab,f))
    if seg[2]>seg[4]: w('.zero %d'%(seg[2]-seg[4]))
    for a,v in slots.items():
        if seg[1]<=a<seg[1]+seg[4]:
            w('.reloc %s+%d, R_X86_64_64, %s'%(lab,a-seg[1],'eng_text+%d'%v[1] if v[0]=='r' else '%s%+d'%(sym(v[1]),v[2]) if v[0]=='s' else 'dw_unsupported'))
def sym(n): return cname(n) if cname(n) in SHIM else '"%s"'%n[1:]
data('.data.const',DC,'aw'); data('.data.eng',DA,'aw')
w('.section .init_array,"aw",@init_array\n.balign 8\n.quad dw_early_init')
ini=[a for a in INIT if ENG(a)]
w('.section .rodata.inits,"a",@progbits\n.balign 4\n.globl dw_inits,dw_ninits\n.hidden dw_inits,dw_ninits\ndw_ninits: .long %d\ndw_inits:'%len(ini))
for a in ini: w('.long %d'%(a-BASE))
td=r['sects'].get('__DATA,__thread_data'); tb=r['sects'].get('__DATA,__thread_bss'); tv=r['sects']['__DATA,__thread_vars']
lo=td[0] if td and td[1] else tb[0]; hi=tb[0]+tb[1] if tb else td[0]+td[1]
w('.globl dw_tls_tmpl,dw_tls_size\n.hidden dw_tls_tmpl,dw_tls_size\n.balign 8\ndw_tls_size: .quad %d\n.section .data.rel.ro.tl,"aw",@progbits\n.balign 8\ndw_tls_tmpl: .quad eng_text+%d'%(hi-lo,lo-BASE))
w('.globl eng_base\n.hidden eng_base\n.set eng_base,eng_text')
for n,v in defaddr.items():
    if n.startswith(('_wxime_','_net_','_create_net_api_context','_destroy_net_api_context')): w('.globl %s\n.type %s,@function\n.set %s,eng_text+%d'%(n[1:],n[1:],n[1:],v-BASE))
# 内部符号，方便 gdb/回溯
seen=set()
for v,n in defs:
    if ENG(v):
        k=re.sub(r'[^A-Za-z0-9_.$]','_',n[1:])
        if k and k not in seen and not k.startswith('wxime_'): seen.add(k); w('.type "e.%s",@function\n.set "e.%s",eng_text+%d'%(k,k,v-BASE))
# eh_frame
w('.section .data.rel.ro.pers,"aw",@progbits\n.balign 8\npers_ref: .quad __gxx_personality_v0\n.section .eh_frame,"a",@progbits')
def cie(tag,aug,extra): w('%s: .long 9f-8f\n8: .long 0\n.byte 1\n.asciz "%s"\n.uleb128 1\n.sleb128 -8\n.uleb128 16\n%s\n.byte 0x0c\n.uleb128 7\n.uleb128 8\n.byte 0x90\n.uleb128 1\n.balign 4\n9:'%(tag,aug,extra))
cie('cie0','zR','.uleb128 1\n.byte 0x1b'); cie('cie1','zPLR','.uleb128 7\n.byte 0x9b\n.long pers_ref-.\n.byte 0x1b\n.byte 0x1b')
for (f_,enc),(nx,_) in zip(ents,ents[1:]):
    if not ENG(f_+BASE) or nx<=f_: continue
    c=cfi(f_,enc); stat[(enc>>24)&15]+=1
    if c is None: continue
    ls=lsda.get(f_) if enc&0x40000000 else None
    if (enc>>24)&15==4 and ls is None and f_ in lsda: ls=lsda[f_]
    w('.long 9f-8f\n8: .long .-%s\n.long eng_text+%d-.\n.long %d'%('cie1' if ls else 'cie0',f_,nx-f_))
    w('.uleb128 4\n.long eng_text+%d-.'%ls if ls else '.uleb128 0')
    w('.byte '+','.join(map(str,c))+'\n.balign 4\n9:')
open('out/eng.s','w').write('\n'.join(L)+'\n')
b0=0x2000000
open('out/eng.ld','w').write("""SECTIONS {
 . = SIZEOF_HEADERS;
 .dynsym : { *(.dynsym) } .gnu.version : { *(.gnu.version) } .gnu.version_r : { *(.gnu.version_r) } .gnu.hash : { *(.gnu.hash) } .hash : { *(.hash) } .dynstr : { *(.dynstr) }
 .rela.dyn : { *(.rela.dyn) } .relr.dyn : { *(.relr.dyn) } .rela.plt : { *(.rela.plt) }
 .rodata : { *(.rodata .rodata.*) } .gcc_except_table : { *(.gcc_except_table .gcc_except_table.*) } .eh_frame_hdr : { *(.eh_frame_hdr) } .eh_frame : { *(.eh_frame) }
 . = 0x%x; .text.eng : { *(.text.eng) }
 . = 0x%x; .data.const : { *(.data.const) }
 . = 0x%x; .data.eng : { *(.data.eng) }
 . = 0x%x; .text : { *(.text .text.*) } .init : { *(.init) } .fini : { *(.fini) } .plt : { *(.plt) }
 . = ALIGN(0x1000); .tdata : { *(.tdata .tdata.*) } .tbss : { *(.tbss .tbss.*) } .init_array : { *(.init_array .init_array.*) } .fini_array : { *(.fini_array .fini_array.*) } .data.rel.ro : { *(.data.rel.ro .data.rel.ro.*) } .dynamic : { *(.dynamic) } .got : { *(.got) } .got.plt : { *(.got.plt) } .data : { *(.data .data.*) } .bss : { *(.bss .bss.*) }
}
"""%(b0,b0+DC[1]-BASE,b0+DA[1]-BASE,b0+((DA[1]+DA[2]-BASE+0xffff)&~0xffff)))
print('MISSING used:',sorted(missing)); print('slots',len(slots),'imports',len(imps),'unsupported',len(unsup),'inits',len(ini),'unwind',dict(stat),'tls',hi-lo,'weak-ext',nweak)
