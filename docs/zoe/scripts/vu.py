import sys,struct,collections,glob,os
d=open(sys.argv[1],'rb').read()
SH=[(a-0x200000+0x1000,n) for a,n in [(0x4add30,0x800),(0x4ae538,0x800),(0x4aed40,0x800),(0x4af548,0x800),(0x4afd50,0x800),(0x4b0558,0x800),(0x4b0d60,0x800),(0x4b1568,0x310),(0x4b1890,0x658)]]
names={0:'LQ',1:'SQ',4:'ILW',5:'ISW',8:'IADDIU',0x11:'FCSET/..',0x12:'FCAND',0x14:'FSEQ',0x16:'FSAND',0x18:'FMEQ',0x1a:'FMAND',0x20:'B',0x21:'BAL',0x24:'JR',0x25:'JALR',0x28:'IBEQ',0x29:'IBNE',0x2c:'IBLTZ',0x2d:'IBGTZ',0x2e:'IBLEZ',0x2f:'IBGEZ'}
sp={0x6c:'XTOP?',}
for o,n in SH:
    c=collections.Counter()
    for i in range(0,n,8):
        lo,up=struct.unpack_from('<2I',d,o+i)
        if up>>31&1: c['LOI']+=1; continue
        op=lo>>25
        if op==0x40:
            f=lo&0x3f
            if f>=0x3c:
                k=((lo>>6)&31)<<2|(f&3)
                nm={0x6c:'XGKICK',0x68:'XTOP',0x69:'XITOP',0x34:'LQI',0x35:'SQI',0x36:'LQD',0x37:'SQD',0x38:'DIV',0x39:'SQRT',0x3a:'RSQRT',0x3e:'ILWR',0x3f:'ISWR'}.get(k)
                if k>=0x70 : nm='EFU'
                if nm: c[nm]+=1
        else: c[names.get(op,hex(op))]+=1
        if up>>30&1: c['E-bit']+=1
    print(hex(o),n,dict(c))
