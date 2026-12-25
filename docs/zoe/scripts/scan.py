import sys,struct,collections
d=open(sys.argv[1],'rb').read()
base=0x200000;off=0x1000;n=0x28f684
w=struct.unpack('<%dI'%(n//4),d[off:off+n])
C=collections.Counter();jal=set();vcall=collections.Counter();jr=0;sysc=[];mm=collections.Counter()
for i,x in enumerate(w):
    pc=base+i*4;op=x>>26;fn=x&63
    if op==0x1c: C['MMI']+=1
    elif op==0x1e: C['lq']+=1
    elif op==0x1f: C['sq']+=1
    elif op==0x36: C['lqc2']+=1
    elif op==0x3e: C['sqc2']+=1
    elif op==0x11: C['cop1']+=1
    elif op==0x12:
        rs=(x>>21)&31
        if rs&16:
            C['vu0macro']+=1
            f=x&0x3f
            if f in(0x38,0x39): vcall[(('vcallms','vcallmsr')[f-0x38],hex((x>>6)&0x7fff))]+=1
        else: C['cop2move/ctl']+=1
    elif op==3: jal.add((x&0x3ffffff)<<2)
    elif op==0 and fn==9: C['jalr']+=1
    elif op==0 and fn==8 and ((x>>21)&31)!=31: C['jr nonra (switch)']+=1
    elif x==0x03e00008: C['jr ra']+=1
    elif op==0 and fn==12: C['syscall']+=1
    elif op==16: C['cop0']+=1
    if op==15:
        im=x&0xffff
        if im in(0x1000,0x1100,0x1200,0x7000,0x1001): mm[hex(im)]+=1
    if x==0: C['nop']+=1
print(len(w),C.most_common());print('jal targets',len(jal),'in text',sum(base<=t<base+n for t in jal),'outside',[hex(t) for t in jal if not base<=t<base+n][:20])
print(vcall.most_common(30));print(mm)
