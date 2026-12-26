"""med_test.py med_test.exe FOLDER: builds small OctaMED songs, plays them and checks pitch, volume, timing and flow."""
import sys,struct,subprocess,os
import numpy as np
exe,out=sys.argv[1],sys.argv[2]; os.makedirs(out,exist_ok=True); bad=0; done=0
B=struct.pack
PAL=3546895
def smp(data,typ=0): return B('>Ih',len(data) if not typ&0x20 else len(data)//2,typ)+data
def synth(vol,wav,forms,vs=1,ws=1,hybrid=None,rep=0,replen=0):
    head=278+4*len(forms if hybrid is None else [0]); body=b''; ptr=[]
    if hybrid is not None: ptr=[head]; body=smp(hybrid)
    else:
        for w in forms: ptr.append(head+len(body)); body+=B('>H',len(w)//2)+w
    s=B('>IhB3xHHHHBBH',head+len(body),-1 if hybrid is None else -2,0,rep,replen,len(vol),len(wav),vs,ws,len(ptr))
    return s+bytes(vol).ljust(128,b'\xff')+bytes(wav).ljust(128,b'\xff')+b''.join(B('>I',p) for p in ptr)+body
def med(blocks,ins,seq=(0,),ver=0,tempo=33,tpl=6,flags=0x30,flags2=0,strans=(),vols=(),loops=(),ext=None,transp=0,trk=(),master=64,pans=None,sections=None,title=b'Test',pages={}):
    """blocks: lists of lines of (note, instrument, command, data) per track"""
    f=bytearray(52); fix=[]
    def put(b):
        if len(f)&1: f.append(0)
        a=len(f); f.extend(b); return a
    song=put(bytes(788))
    bl=[]
    for k,b in enumerate(blocks):
        w=len(b[0]); d=b''
        for line in b:
            for n,i,c,p in line: d+=bytes([n|(i&16)<<3|(i&32)<<1,(i&15)<<4|c,p]) if ver==0 else bytes([n,i,c,p])
        if ver==0: bl.append(put(bytes([w,len(b)-1])+d))
        else:
            info=0
            if k in pages:
                pg=put(b''.join(bytes(x) for line in pages[k] for x in line)); t=put(B('>HHI',1,0,pg)); info=put(B('>IIII',0,0,0,t)+bytes(20))
            bl.append(put(B('>HHI',w,len(b)-1,info)+d))
    ba=put(b''.join(B('>I',a) for a in bl)); ia=[put(i) if i else 0 for i in ins]; sa=put(b''.join(B('>I',a) for a in ia))
    names=put(b''.join((b'Instrument %d'%(i+1)).ljust(40,b'\0') for i in range(len(ins)))); t=put(title+b'\0')
    e=0; es=0
    if ext: es=len(ext[0]); e=put(b''.join(ext))
    x=put(B('>IIHHIIIHHI',0,e,len(ext or ()),es,0,0,names,len(ins),40,0)+bytes(12)+B('>II',t,len(title)+1)+bytes(32))
    s=bytearray(788)
    for i in range(len(ins)):
        r,l=loops[i] if i<len(loops) else (0,0); s[i*8:i*8+8]=B('>HHBBBb',r//2,l//2,0,0,vols[i] if i<len(vols) else 64,strans[i] if i<len(strans) else 0)
    B_=struct.pack_into; B_('>H',s,504,len(blocks))
    if ver<2: B_('>H',s,506,len(seq)); s[508:508+len(seq)]=bytes(seq); s[770:786]=bytes(trk).ljust(16,b'\x40')
    else:
        sections=sections or [list(seq)]
        ps=[put(bytes(40)+B('>H',len(q))+b''.join(B('>H',v) for v in q)) for q in sections]
        B_('>HII',s,506,len(sections),put(b''.join(B('>I',p) for p in ps)),put(b''.join(B('>H',i) for i in range(len(ps)))))
        if trk: B_('>IH',s,516,put(bytes(trk)),len(trk))
        if pans: B_('>H',s,520,len(pans)); B_('>I',s,524,put(b''.join(B('>b',p) for p in pans)))
        B_('>H',s,522,len(ps))
    B_('>HbBBB',s,764,tempo,transp,flags,flags2,tpl); s[786]=master; s[787]=len(ins)
    f[song:song+788]=s; f[0:52]=B('>4sIIHHIB3xIIII',b'MMD%d'%ver,len(f),song,0,0,ba,0,sa,0,x,0)+bytes(12)
    return bytes(f)
def run(name,data,ticks,raw=None):
    p=os.path.join(out,name+'.med'); open(p,'wb').write(data)
    r=subprocess.run([exe,p,str(ticks)]+([os.path.join(out,raw)] if raw else []),capture_output=True,text=True); L=r.stdout.splitlines()
    if r.returncode: return L or ['crash %d'%r.returncode],[]
    T=[]
    for l in L:
        w=l.split()
        if w[0]=='tick': T.append((tuple(map(int,w[1:4])),int(w[4]),[tuple(float(q) for q in v.split(':')) for v in w[5:]]))
    return L[0],T
def ck(what,got,want,tol=0):
    global bad,done; done+=1
    g,w=np.array(got,float),np.array(want,float)
    if g.shape!=w.shape or not np.all(np.abs(g-w)<=tol*np.abs(w)+1e-9): bad+=1; print('WRONG',what,'\n  got ',got,'\n  want',want)
hz=lambda per: PAL/per
E=(0,0,0,0)
def one(*cmds,lines=4): return [[c] if isinstance(c,tuple) else c for c in cmds]+[[E]]*(lines-len(cmds))
ramp=bytes((i*2)&255 for i in range(4096)); loop=[(0,4096)]
F=lambda T,i=0:[t[2][i][0] for t in T]; V=lambda T,i=0:[t[2][i][1] for t in T]; ON=lambda T,i=0:[t[2][i][2] for t in T]

# pitch: C-1 is period 856; the three octaves; notes above them in the highest again
h,T=run('pitch',med([one((1,1,0,0),(13,1,0,0),(25,1,0,0),(37,1,0,0))],[smp(ramp)],loops=loop),24)
ck('pitch',F(T)[::6],[hz(856),hz(428),hz(214),hz(214)],1e-4); ck('song line',h.split()[1:3],['1','1'])
h,T=run('trans',med([one((13,1,0,0))],[smp(ramp)],loops=loop,strans=[-12],transp=3),1); ck('transpose',F(T),[hz(720)],1e-4)
# tempo: 33 and 6 ticks is 49.8 Hz; 1-10; lines per beat; 8 channels
def left(**k): return run('tempo',med([one(E)],[smp(ramp)],**k),1)[1][0][1]
ck('tempo 33',left(tempo=33),48000*(470000//33)/709379,1e-3); ck('tempo 6',left(tempo=6),48000*14502/709379,1e-3)
ck('125 BPM, 4 lines',left(tempo=125,flags2=0x23),960); ck('8 tracks, tempo 6',left(tempo=6,flags=0x70),48000*2.5/123,2e-3)
ck('tempo command',[t[1] for t in run('t2',med([one(E,(0,0,15,66))],[smp(ramp)]),7)[1]][::6],[48000*14242/709379,48000*7121/709379],3e-3)
# slides: on the first tick too, unless the song says as ProTracker
for fl,w in ((0x10,[856-4*i for i in range(1,7)]),(0x30,[856-4*i for i in range(6)])): ck('slide %x'%fl,F(run('sl',med([one((1,1,1,4))],[smp(ramp)],flags=fl,loops=loop),6)[1]),[hz(p) for p in w],1e-4)
ck('slide once',F(run('s1',med([one((1,1,0x11,4))],[smp(ramp)],ver=1,loops=loop),3)[1]),[hz(852)]*3,1e-4)
T=run('port',med([one((1,1,0,0),(6,1,3,60),(0,0,3,0))],[smp(ramp)],loops=loop),18)[1]
ck('portamento',F(T)[6:],[hz(max(640,856-60*i)) for i in range(6)]+[hz(640)]*6,1e-4)
ck('arpeggio',F(run('arp',med([one((1,1,0,0x47))],[smp(ramp)],loops=loop),6)[1]),[hz(p) for p in (856,678,570)]*2,1e-4)
def vib(c): f=F(run('vib',med([one((1,1,c,0x88),lines=1)],[smp(ramp)],ver=1,tpl=16,loops=loop),16)[1]); p=[PAL/x for x in f]; return max(p)-min(p)
ck('vibrato twice as deep as ProTracker\'s',[vib(4),vib(0x14)],[64,32],.05)
# volume
ck('volume hex',V(run('v',med([one((1,1,12,0x20))],[smp(ramp)],loops=loop),1)[1]),[32]); ck('volume decimal',V(run('v',med([one((1,1,12,0x20))],[smp(ramp)],flags=0x20,loops=loop),1)[1]),[20])
ck('default volume',V(run('v',med([one((1,1,12,0x90),(1,1,0,0))],[smp(ramp)],loops=loop),7)[1])[::6],[16,16])
ck('volume slide',V(run('v',med([one((1,1,13,3))],[smp(ramp)],loops=loop),6)[1]),[64-3*i for i in range(6)])
ck('track and master volume',V(run('v',med([one((1,1,0,0))],[smp(ramp)],loops=loop,trk=[32],master=32),1)[1]),[16])
ck('cut',V(run('v',med([one((1,1,0x18,4))],[smp(ramp)],ver=1,loops=loop),6)[1]),[64]*4+[0]*2)
# hold and decay, note off, held on
ck('hold',ON(run('h',med([one((1,1,8,3))],[smp(ramp)],loops=loop),6)[1]),[1,1,0,0,0,0]); ck('hold, decay 8',V(run('h',med([one((1,1,8,0x83))],[smp(ramp)],loops=loop),6)[1]),[64,64,56,48,40,32])
ck('held on',ON(run('h',med([one((1,1,0,0),(0,1,0,0),(0,0,0,0),lines=3)],[smp(ramp)],loops=loop,ext=[bytes([8,0,0,0])]),18)[1]),[1]*13+[0]*5)
ck('off',ON(run('h',med([one((1,1,0,0),(0,0,15,255))],[smp(ramp)],loops=loop),8)[1]),[1]*6+[0]*2)
# late and repeated notes
ck('delay',ON(run('d',med([one((1,1,0x1f,0x20))],[smp(ramp)],ver=1,loops=loop),6)[1]),[0,0,1,1,1,1]); ck('half a line later',ON(run('d',med([one((1,1,15,0xf2))],[smp(ramp)],loops=loop),6)[1]),[0,0,0,1,1,1])
# flow
def flow(b,n,**k): T=run('f',med(b,[smp(ramp)],**k),n*6)[1]; return [t[0][:2] for t in T][5::6]
ck('position jump',flow([one((0,0,11,1)),one(E,lines=2)],3,seq=(0,1)),[(1,0),(1,1),(0,0)]); ck('next',flow([one((0,0,15,0)),one(E,lines=2)],2,seq=(0,1)),[(1,0),(1,1)])
ck('next at a line',flow([one((0,0,0x1d,2)),one(E)],2,seq=(0,1),ver=1),[(1,2),(1,3)]); ck('loop',flow([one((0,0,0x16,0),(0,0,0x16,2),E,lines=3)],7,ver=1),[(0,1),(0,0),(0,1),(0,0),(0,1),(0,2),(0,0)])
ck('line again',flow([one((0,0,0x1e,2),E,lines=2)],4,ver=1),[(0,0),(0,0),(0,1),(0,0)]); ck('stop',flow([one(E,(0,0,15,0xfe))],2),[(0,1),(0,0)])
ck('sections',flow([one(E,lines=1),one(E,lines=2)],5,ver=2,sections=[[0,0x8001,1],[0,0]]),[(1,0),(1,1),(2,0),(3,0),(0,0)])
# 8 tracks and instrument numbers over 31 in MMD0, MMD1 command pages
b=[[(1+i,40,0,0) for i in range(8)]]; T=run('t8',med([b],[b'']*39+[smp(ramp)],loops=[(0,0)]*39+loop,flags=0x70),1)[1]; ck('8 tracks',[v[0] for v in T[0][2]],[hz(p) for p in (856,808,762,720,678,640,604,570)],1e-4)
ck('second command',V(run('pg',med([one((1,1,0,0),lines=1)],[smp(ramp)],ver=1,loops=loop,pages={0:[[(12,16)]]}),1)[1]),[16])
# synth sounds: C-1 is period 3424, volumes, waves, envelope, slides, arpeggio, jumps
w=[bytes([64]*16+[192]*16),bytes([32]*16+[224]*16),bytes([(i*2-128)&255 for i in range(128)])]
def sy(v,q,n=8,**k): return run('sy',med([one((25,1,0,0),lines=8)],[synth(v,q,w,**k)]),n)[1]
T=sy([64,32,16,0xff],[0,1,0xff]); ck('synth volumes',V(T),[64,32]+[16]*6); ck('synth pitch',F(T),[hz(856)]*8,1e-4)
ck('synth speed and wait',V(sy([0xf0,2,40,30,0xf1,2,20,0xff],[0,0xff],9)),[40,40]+[30]*6+[20])
ck('synth volume slide',V(sy([64,0xf2,5,0xfb],[0,0xff])),[64,64,59,54,49,44,39,34]); ck('synth slide',F(sy([64,0xff],[0xf2,8,0,0xff],4)),[hz(856+8*i) for i in range(4)],1e-4)
ck('synth arpeggio',F(sy([64,0xff],[0xfc,0,3,7,0xfd,0,0xff],6)),[hz(p) for p in (856,720,570)]*2,1e-3); ck('envelope',V(sy([0xf4,2,0xfb],[0,0xff],5))[1:],[0,0,1,1])
ck('table loop without a pause ends',len(sy([0xf3,1,0xfe,0],[0xfe,0],3)),3)
T=run('hy',med([one((13,1,0,0))],[synth([64,48,0xff],[0xff],[],hybrid=ramp,rep=0,replen=2048)]),3)[1]; ck('hybrid',[F(T),V(T)],[[hz(428)]*3,[64,48,48]],1e-4)
# MMD3: 16 bits, there and back, panning, the sound itself
s16=b''.join(B('>h',int(20000*np.sin(i*2*np.pi/64))) for i in range(4096)); s8=bytes(int(20000*np.sin(i*2*np.pi/64))//256&255 for i in range(4096))
def snd(name,data,typ,**k):
    run(name,med([[[(37,1,0,0)]]*8],[smp(data,typ)],ver=3,flags2=0xa3,tempo=125,**k),40,name+'.raw'); return np.fromfile(os.path.join(out,name+'.raw'),'<i2').reshape(-1,2).astype(float)[1000:5600]
kk=dict(loops=[(0,4096)]); a=snd('w8',s8,0,**kk); b=snd('w16',s16,16,loops=[(0,8192)]); ck('16 bits as 8',np.corrcoef(a[:,0],b[:,0])[0,1],1,.001)
ck('middle',a[:,0].std()/a[:,1].std(),1,.01); p=snd('pan',s8,0,pans=[-16],**kk); ck('left',[p[:,1].std(),p[:,0].std()/a[:,0].std()],[0,2],.02)
sp=np.abs(np.fft.rfft(a[:4500,0])); ck('Hz heard',np.argmax(sp)*48000/4500,hz(428)/64,.05)
st=snd('st',s8+bytes(4096),0x20,**kk); ck('stereo sample',[st[:,1].std()],[0])
half=bytes(range(0,100)); r=snd('fold',half,0,ext=[bytes([0,0,0,0,0,9,0,0,0,0])+B('>II',0,100)],loops=[(0,100)]); d=np.diff(r[:,0]); ck('there and back: no jumps',np.abs(d).max()<np.abs(r).max()/20,True)
# not songs
for n,d in (('old',b'MED\x04'+bytes(2000)),('short',b'MMD1'+bytes(20)),('empty',b'MMD0'+bytes(3000))): ck('refused '+n,run(n,d,1)[0][0].startswith('error'),True)
print(done,'checks,',bad,'wrong'); sys.exit(bad!=0)
