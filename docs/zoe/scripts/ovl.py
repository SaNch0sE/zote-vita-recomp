import sys,struct,collections
f=open(sys.argv[1],'rb');B=298*2048
f.seek(B);h=f.read(1<<20)
def de(o):
    f.seek(B+o);b=f.read(32);return b[:8].split(b'\0')[0].decode('latin1'),struct.unpack('<6I',b[8:])
def walk(e,p=''):
    n,(sd,so,fc,fo,_,_)=e
    if sd:
        for i in range(sd): yield from walk(de(so+32*i),p+'/'+n)
    else:
        for i in range(fc):
            f.seek(B+fo*2048+32*i);b=f.read(32);yield p+'/'+n+'/'+b[:16].split(b'\0')[0].decode('latin1'),*struct.unpack('<2I',b[16:24])
allj=set();regs=set()
for n,off,size in walk(de(0)):
    if not n.endswith('.bin'): continue
    f.seek(B+off*2048);w=struct.unpack('<%dI'%(size//4),f.read(size))
    j=[(x&0x3ffffff)<<2 for x in w if x>>26==3];allj|=set(j)
    br=sum(1 for x in w if x>>26 in(4,5,6,7,20,21,22,23,1));jr=[hex(x) for x in w if x>>26==0 and x&63 in(8,9)];jj=[hex((x&0x3ffffff)<<2) for x in w if x>>26==2]
    print(n,size,'branches',br,'jr',jr,'j',jj,collections.Counter(map(hex,j)).most_common(2))
    if 'fa1' in n: print([hex(x) for x in w[:16]],[hex(x) for x in w[-12:]])
print('distinct call targets',len(allj),'min',hex(min(allj)),'max',hex(max(allj)))
