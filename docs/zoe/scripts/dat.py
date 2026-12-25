import sys,struct,collections
f=open(sys.argv[1],'rb'); B=int(sys.argv[2])*2048
def rd(o,n): f.seek(B+o); return f.read(n)
def dirent(o): 
    b=rd(o,32); return b[:8].split(b'\0')[0].decode('latin1'),*struct.unpack('<6I',b[8:])
files=[]
def walk(e,p):
    n,sd,so,fc,fo,_,_=e; p=p+'/'+n
    if sd and sd<5000:
        for i in range(sd): walk(dirent(so+32*i),p)
    else:
        for i in range(min(fc,20000)):
            b=rd(fo*2048+32*i,32)
            if b[0]: files.append((p+'/'+b[:16].split(b'\0')[0].decode('latin1'),*struct.unpack('<4I',b[16:])))
walk(dirent(0),'')
print(len(files),'files',sum(x[2] for x in files)/1e6,'MB')
ext=collections.defaultdict(lambda:[0,0])
for x in files: e=x[0].rsplit('.',1)[-1]; ext[e][0]+=1; ext[e][1]+=x[2]
print({k:(v[0],round(v[1]/1e6,1)) for k,v in sorted(ext.items(),key=lambda t:-t[1][1])[:30]})
bins=[x for x in files if x[0].endswith('.bin')]
for x in bins[:60]:
    d=rd(x[1]*2048,x[2]); w=struct.unpack('<%dI'%(len(d)//4),d[:len(d)//4*4])
    jr=w.count(0x03e00008); sp=sum((v>>16)==0x27bd for v in w)
    jal=sum(v>>26==3 for v in w)
    print(x[0],x[2],'jr_ra',jr,'addiu_sp',sp,'jal',jal,d[:32].hex(' ',4))
