# SPDX-License-Identifier: GPL-2.0-or-later
# mod_test.py EXE LIBMODPLUG.dll [FILE.mod ...]: modplay.c against libmodplug: the length and sound
# of whole files, and pitch and volume of generated files with one effect each.
import ctypes,subprocess,sys,os,tempfile,struct
import numpy as np
exe=os.path.abspath(sys.argv[1]); lib=ctypes.CDLL(os.path.abspath(sys.argv[2]))
class S(ctypes.Structure): _fields_=[(n,ctypes.c_int) for n in 'mFlags mChannels mBits mFrequency mResamplingMode mStereoSeparation mMaxMixChannels mReverbDepth mReverbDelay mBassAmount mBassRange mSurroundDepth mSurroundDelay mLoopCount'.split()]
s=S(); lib.ModPlug_GetSettings(ctypes.byref(s)); s.mFlags=0; s.mChannels=2; s.mBits=16; s.mFrequency=44100; s.mResamplingMode=1; s.mLoopCount=0; lib.ModPlug_SetSettings(ctypes.byref(s))
lib.ModPlug_Load.restype=ctypes.c_void_p; lib.ModPlug_Load.argtypes=[ctypes.c_char_p,ctypes.c_int]; lib.ModPlug_Read.argtypes=[ctypes.c_void_p,ctypes.c_void_p,ctypes.c_int]; lib.ModPlug_GetLength.argtypes=[ctypes.c_void_p]
def ref(d,sec,rate=44100):          # it rounds a tick to whole values: rate = tempo * 400 fits
    s.mFrequency=rate; lib.ModPlug_SetSettings(ctypes.byref(s)); m=lib.ModPlug_Load(d,len(d)); n=int(sec*rate)*4; b=ctypes.create_string_buffer(n); lib.ModPlug_Read(m,b,n)
    return np.frombuffer(b.raw,'<i2').reshape(-1,2).astype(float).sum(1),lib.ModPlug_GetLength(m)/1000
tmp=tempfile.mkdtemp()
def ours(d,sec):
    p=os.path.join(tmp,'x.mod'); o=os.path.join(tmp,'x.raw'); open(p,'wb').write(d)
    t=subprocess.run([exe,p,o,str(sec)],capture_output=True,text=True,errors='replace').stdout
    return np.fromfile(o,'<i2').reshape(-1,2).astype(float).sum(1),t
def spect(x,rate):          # 25 frames a second, 40 bands
    n=int(rate*.04); k=len(x)//n; w=np.abs(np.fft.rfft(x[:k*n].reshape(k,n)*np.hanning(n),axis=1)); f=np.fft.rfftfreq(n,1/rate)
    e=np.geomspace(60,9000,41); return np.log1p(np.stack([w[:,(f>=a)&(f<max(b,a+25))].sum(1) for a,b in zip(e,e[1:])],1)/n)
bad=0
for p in sys.argv[3:]:
    d=open(p,'rb').read(); tempo=next((d[1087+d[952]*1024+i*4] for i in range(256) if d[1086+d[952]*1024+i*4]&15==15 and d[1087+d[952]*1024+i*4]>31),125)
    a,t=ours(d,120); b,l=ref(d,120,tempo*400)
    A,B=spect(a,48000),spect(b,tempo*400); k=min(len(A),len(B)); A,B=A[:k],B[:k]
    r=[np.corrcoef(A[i:i+250].ravel(),B[i:i+250].ravel())[0,1] for i in range(0,k-250,250)]
    print(os.path.basename(p),t.splitlines()[0],'| libmodplug',l,'s | likeness per 10 s: %.3f-%.3f'%(min(r),max(r)),'peak',int(abs(a).max()/2)); print('   ',' '.join('%.2f'%x for x in r)); bad+=np.median(r)<.9
# one looped sine wave of 32 values; the rows as (note period, instrument, command, parameter)
def mod(rows,fine=0,chan=1):
    w=bytes(int(round(100*np.sin(2*np.pi*i/32)))&255 for i in range(32))*4
    h=b'test'.ljust(20,b'\0')+b'sine'.ljust(22,b'\0')+struct.pack('>HBBHH',64,fine&15,64,0,64)+(bytes(22)+struct.pack('>HBBHH',0,0,0,0,1))*30
    q=bytearray(1024)
    for i,(n,s,c,x) in enumerate(rows): q[i*16:i*16+4]=bytes([(s&0xf0)|n>>8,n&255,(s&15)<<4|c,x])
    return h+bytes([1,127])+bytes(128)+b'M.K.'+bytes(q)+w
def track(x,rate,ms=20):    # pitch (Hz) and loudness of each tick, away from its edges
    n=int(rate*ms/1000); f=[];v=[]
    for i in range(len(x)//n):
        y=x[i*n+n//5:(i+1)*n]; v.append(np.sqrt((y*y).mean())); z=np.where((y[:-1]<0)&(y[1:]>=0))[0]
        z=z+(-y[z])/(y[z+1]-y[z]) if len(z) else z
        f.append((len(z)-1)/(z[-1]-z[0])*rate if len(z)>1 else 0)
    return np.array(f),np.array(v)
C,E,G,HI=428,339,285,214
cases={'plain':[(C,1,0,0),(E,1,0,0),(HI,1,0,0)],'arpeggio':[(C,1,0,0x47)]+[(0,0,0,0x47)]*4,'slide up':[(C,1,1,4)]+[(0,0,1,4)]*4,'slide down':[(C,1,2,5)]+[(0,0,2,5)]*4,
 'glide':[(C,1,0,0),(HI,0,3,8)]+[(0,0,3,0)]*6,'glide and slide':[(C,1,0,0),(HI,0,3,8),(0,0,5,2),(0,0,5,2)],'vibrato':[(C,1,4,0x48)]+[(0,0,4,0)]*6,'vibrato and slide':[(C,1,4,0x48),(0,0,6,3),(0,0,6,3)],
 'tremolo':[(C,1,0xc,0x20),(0,0,7,0x46)]+[(0,0,7,0)]*5,'volume':[(C,1,0xc,0x40),(0,0,0xc,0x10),(0,0,0xc,0x30)],'volume slide':[(C,1,0xc,0),(0,0,0xa,0x40),(0,0,0xa,0x40),(0,0,0xa,3),(0,0,0xa,3)],
 'fine slides':[(C,1,0xe,0x18),(0,0,0xe,0x18),(0,0,0xe,0x2f),(0,0,0xe,0xb8),(0,0,0xe,0xb8),(0,0,0xe,0xa4)],'note cut':[(C,1,0xe,0xc2),(E,1,0,0)],'note delay':[(C,1,0,0),(E,1,0xe,0xd3),(0,0,0,0)],
 'pattern delay':[(C,1,0xe,0xe2),(E,1,0,0)],'pattern loop':[(C,1,0,0),(E,1,0xe,0x60),(G,1,0,0),(HI,1,0xe,0x62),(C,1,0,0)],'speed':[(C,1,0xf,3),(E,1,0,0),(G,1,0xf,9),(C,1,0,0)],
 'break':[(C,1,0,0),(E,1,0xd,0),(G,1,0,0)],'glissando':[(C,1,0xe,0x31),(HI,0,3,8)]+[(0,0,3,0)]*6,'ramp vibrato':[(C,1,0xe,0x41),(0,0,4,0x4f)]+[(0,0,4,0)]*5,'square vibrato':[(C,1,0xe,0x42),(0,0,4,0x4f)]+[(0,0,4,0)]*5}
simpler={'vibrato','vibrato and slide','tremolo','break','glissando','ramp vibrato','square vibrato'}   # libmodplug does not do these as ProTracker does
def one(name,rows,fine=0):
    d=mod(rows+[(0,0,0xc,0)],fine); sec=sum(1 for _ in rows)*.12*1.6+.1
    a,_=ours(d,sec); b,_l=ref(d,sec); fa,va=track(a,48000); fb,vb=track(b,44100); k=min(len(fa),len(fb)); fa,va,fb,vb=fa[:k],va[:k],fb[:k],vb[:k]
    va=va/max(va.max(),1); vb=vb/max(vb.max(),1); on=(va>.08)&(vb>.08)&(fa>0)&(fb>0)
    cents=np.abs(1200*np.log2(fa[on]/fb[on])); dv=np.abs(va-vb)
    ok=np.sort(cents)[-2:].min()<12 and np.sort(dv)[-3:].min()<.12
    print(('ok    ' if ok else 'known ' if name in simpler else 'DIFFERS'),name.ljust(18),'pitch off by %.1f cents (worst %.1f), volume by %.3f (worst %.3f), %d ticks'%(np.median(cents),cents.max(),np.median(dv),dv.max(),on.sum()))
    if not ok and name not in simpler: print('   ours',np.round(fa[:36]).astype(int),np.round(va[:36],2),'\n   ref ',np.round(fb[:36]).astype(int),np.round(vb[:36],2))
    return not ok and name not in simpler
for n,r in cases.items(): bad+=one(n,r)
for f in (1,7,-8,-1): bad+=one(f'finetune {f}',[(C,1,0,0),(E,1,0,0x37)],f)
print(bad,'different'); sys.exit(bad!=0)
