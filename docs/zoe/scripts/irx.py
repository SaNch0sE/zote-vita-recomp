import sys,struct
for p in sys.argv[1:]:
    d=open(p,'rb').read(); r=[]
    i=0
    while (i:=d.find(b'\x00\x00\xe0\x41',i))>=0:
        n=d[i+12:i+20].split(b'\0')[0].decode('latin1'); j=i+20; k=0; ids=[]
        while struct.unpack_from('<I',d,j)[0]==0x03e00008: ids.append(struct.unpack_from('<I',d,j+4)[0]&0xffff); j+=8
        r.append((n,ids)); i+=4
    print(p.split('/')[-1],len(d),r)
