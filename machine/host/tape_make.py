"""tape_make.py FILE.prg OUT.tap [VERSION] [NAME]: a tape as the C64's KERNAL writes it, as a .tap file."""
import sys,struct
S,M,L=0x30,0x42,0x56
def byte(b):
    o=[L,M]; p=1
    for i in range(8):
        v=b>>i&1; p^=v; o+=[M,S] if v else [S,M]
    return o+([M,S] if p else [S,M])
def block(d,leader):
    c=0
    for b in d: c^=b
    o=[]
    for first in (0x80,0):
        o+=[S]*(leader if first else 0x4f)
        for b in [first|k for k in range(9,0,-1)]+list(d)+[c]: o+=byte(b)
        o+=[L,S]
    return o+[S]*0x4e
def tape(prg,name='TEST',version=1,leader=8000,ntsc=0):
    a=prg[0]|prg[1]<<8; e=a+len(prg)-2
    head=bytes([1 if a==0x801 else 3])+struct.pack('<HH',a,e)+name.encode().ljust(16)[:16]; head=head.ljust(192,b' ')
    p=block(head,leader)+[('gap',300000)]+block(prg[2:],5000)+[('gap',400000)]
    out=b''
    for q in p:
        c=q[1] if isinstance(q,tuple) else q*8
        if version==2: out+=b''.join(bytes([h//8]) if h<2048 else b'\0'+struct.pack('<I',h)[:3] for h in (c//2,c-c//2))
        elif c<2048: out+=bytes([c//8])
        elif version==1: out+=b'\0'+struct.pack('<I',c)[:3]
        else: out+=b'\0'*(c//20000)
    return b'C64-TAPE-RAW'+bytes([version,0,ntsc,0])+struct.pack('<I',len(out))+out
if __name__=='__main__':
    open(sys.argv[2],'wb').write(tape(open(sys.argv[1],'rb').read(),sys.argv[4] if len(sys.argv)>4 else 'TEST',int(sys.argv[3]) if len(sys.argv)>3 else 1))
