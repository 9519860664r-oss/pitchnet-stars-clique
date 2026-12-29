# Renders beats with known keys: MIDI chords/phrases or invented progressions, varied timbres, 808, drums, a voice-like line.
import sys,pickle,time,subprocess,os
from fe import *
MAJ=np.array([0,2,4,5,7,9,11])
LEN=SR*17
def tone(R,pitches,starts,durs,vels,cents=0,kind=None):
    """additive notes; pitches may be fractional"""
    out=np.zeros(LEN,np.float32); kind=kind or R.choice(['saw','square','pluck','pad','bell','sine','organ','guitar'])
    slope={'saw':1,'square':1.1,'pluck':R.uniform(.8,1.6),'pad':R.uniform(1,2),'bell':1.3,'sine':3.5,'organ':.6,'guitar':1.1}[kind]
    P=int(R.integers(4,14)); cut=np.exp(R.uniform(np.log(500),np.log(4500)))
    att={'pad':R.uniform(.05,.4)}.get(kind,R.uniform(.002,.03)); dec=R.uniform(.12,.9) if kind in('pluck','bell','guitar') else None
    uni=R.choice([1,1,2]); det=R.uniform(3,14); vib=R.uniform(0,12)*(R.random()<.3); vf=R.uniform(4,6.5); phs=R.random(16)*6.28
    ih=R.uniform(0,4e-4) if kind in('guitar','pluck') else 0
    for p,s,d,v in zip(pitches,starts,durs,vels):
        a=int(s*SR); rel=.08+.2*(kind=='pad'); n=int((d+rel)*SR); n=min(n,LEN-a)
        if n<64 or a<0: continue
        t=np.arange(n,dtype=np.float32)/SR; f0=440*2**((p-69+cents/100)/12)
        env=np.minimum(1,t/att); 
        if dec: env=env*np.exp(-t/dec)
        env=env*np.clip((d+rel-t)/rel,0,1)*v
        mod=vib/100/12*.693*f0/vf*np.sin(6.28*vf*t) if vib else 0
        y=np.zeros(n,np.float32)
        for u in range(uni):
            du=2**((u-.5*(uni-1))*det/1200)
            for h in range(1,P+1):
                r=h*np.sqrt(1+ih*h*h) if kind!='bell' else [1,2,3.01,4.07,5.43,6.8,8.2,9.6,11,12,13,14,15][h-1]
                f=f0*du*r
                if f>5000: break
                if kind=='square' and h%2==0: continue
                am=h**-slope/(1+(f/cut)**2)
                e=np.exp(-t*h*.8) if kind in('pluck','guitar','bell') else 1
                y+=(am*e*np.sin(6.2832*f*t+phs[h]+(mod*r if vib else 0))).astype(np.float32)
        out[a:a+n]+=y*env
    m=np.abs(out).max(); return out/m if m>0 else out
def bass(R,seq,cents):
    out=np.zeros(LEN,np.float32); dr=R.uniform(1,6); gl=R.random()<.3; dec=R.uniform(.4,2.5); prev=None
    for p,s,d in seq:
        a=int(s*SR); n=min(int(d*SR),LEN-a)
        if n<100: continue
        t=np.arange(n)/SR; f=440*2**((p-69+cents/100)/12)*np.ones(n)
        if gl and prev is not None and R.random()<.4: f*=2**((prev-p)/12*np.exp(-t/.05))
        f*=1+R.uniform(0,1.5)*np.exp(-t/.02)*(R.random()<.6); ph=6.2832*np.cumsum(f)/SR
        out[a:a+n]+=np.tanh(dr*np.sin(ph))*np.exp(-t/dec)*np.minimum(1,(d-t)/.02); prev=p
    return out/max(1e-6,np.abs(out).max())
DR=None
def drums(R,bpm):
    global DR
    if DR is None: DR=np.load('drums.npy',allow_pickle=True).item()
    out=np.zeros(LEN,np.float32); b=60/bpm
    def put(x,at,g):
        a=int(at*SR); n=min(len(x),LEN-a)
        if n>0: out[a:a+n]+=x[:n]*g
    k,s,h,o=[DR[c][R.integers(len(DR[c]))] for c in 'kshp']; bars=int(LEN/SR/(4*b))+1; pat=R.random(16)<.25; pp=R.random(16)<.12; div=R.choice([.25,.5,.5])
    for B in range(bars):
        for i in range(16):
            at=(B*4+i*.25)*b
            if pat[i] or i==0: put(k,at,1)
            if i==8 or (i in(4,12) and bpm<110): put(s,at,.8)
            if pp[i]: put(o,at,.4)
        for q in np.arange(0,4,div): put(h,(B*4+q)*b,.35*R.uniform(.6,1))
    return out/max(1e-6,np.abs(out).max())
def voice(R,scale_pcs,cents,bpm):
    b=60/bpm; t=0; p=R.integers(55,70); P=[];S=[];D=[]
    while t<LEN/SR-.3:
        d=R.choice([.25,.5,.5,1,2])*b
        if R.random()>.2:
            p=int(np.clip(p+R.integers(-4,5),50,76)); 
            while p%12 not in scale_pcs: p-=1
            P.append(p+R.normal(0,.2));S.append(t);D.append(d*.95)
        t+=d
    # one gliding line with vibrato, formants
    if not P: return np.zeros(LEN,np.float32)
    n=LEN; f=np.zeros(n); g=np.zeros(n)
    for p_,s,d in zip(P,S,D): a=int(s*SR);e=min(n,int((s+d)*SR)); f[a:]=p_; g[a:e]=1
    k=int(SR*R.uniform(.01,.06)); ker=np.ones(k)/k; f=np.convolve(f,ker,'same'); g=np.convolve(g,np.ones(200)/200,'same'); tt=np.arange(n)/SR
    f=f+R.uniform(0,.4)*np.sin(6.28*R.uniform(4.5,6.5)*tt); hz=440*2**((f-69+cents/100)/12); ph=6.2832*np.cumsum(hz)/SR; y=np.zeros(n)
    F=[(R.uniform(300,800),120),(R.uniform(900,2000),200),(2600,300)]
    for h in range(1,16): fr=hz*h; y+=np.sin(h*ph)*sum(1/(1+((fr-c)/w)**2) for c,w in F)*(fr<5000)
    y=y*g+R.normal(0,.02,n)*g; return (y/max(1e-6,np.abs(y).max())).astype(np.float32)
def invent(R):
    """progression + melody in a random key"""
    minor=R.random()<.75; root=int(R.integers(12)); mj=(root+3)%12 if minor else root; harm=minor and R.random()<.25
    pcs=[(mj+s)%12 for s in MAJ]; 
    MI=[[0,5,2,6],[0,5,3,4],[0,6,5,6],[0,3],[0,5],[0,2,5,4],[0,3,5,4],[0,0,5,5],[5,6,0,0],[5,4,0,2],[0,6,5,4],[3,0,5,2],[0],[0,1],[5,6,0,2],[3,4,0,0]]
    MA=[[0,4,5,3],[0,5,3,4],[0,3,4,3],[5,3,0,4],[0,2,3,3],[3,4,0,0],[3,4,2,5],[0,3],[1,4,0,5],[0,5,1,4]]
    deg=(MI if minor else MA)[R.integers(16 if minor else 10)]; sc=[(root+(s-3)%12 if minor else root+s) for s in MAJ]; sc=sorted((x-root)%12 for x in sc)
    N=[]; t=0; L=R.choice([2,4,4]); 
    seven=R.random()<.35; octv=int(R.choice([48,60])); 
    while t<48:
        for d in deg:
            ch=[d,d+2,d+4]+([d+6] if seven else [])
            if R.random()<.1: ch=[d,d+4]
            for c in ch:
                q=octv+root%12-(12 if root>7 else 0)+12*(c//7)+sc[c%7]
                if harm and d==4 and (q-root)%12==10: q+=1
                N.append((t,t+L*.97,q))
            t+=L
    mel=[]
    if R.random()<.8:
        p=octv+12+root; rh=R.choice([.25,.5,1],R.integers(3,9)); st=R.integers(-3,4,len(rh)); u=0; dg=int(R.integers(0,7)); g0=dg
        while u<48:
            dg=g0
            for r,s in zip(rh,st):
                dg=int(np.clip(dg+s,-4,11)); mel.append((u,u+r*.9,octv+12+root%12-(12 if root>7 else 0)+12*(dg//7)+sc[dg%7])); u+=r
    return dict(notes=N,mj=mj,lab=(root,int(minor))),(dict(notes=mel) if mel else None),pcs
SET=None
def song(seed):
    global SET
    if SET is None:
        SET=pickle.load(open('midset.pkl','rb')); SET=[o for o in SET]
        song.ch=[o for o in SET if o['kind']=='chords']; song.ph=[o for o in SET if o['kind']=='phrase']; song.kt=[o for o in SET if o['set'][:4]!='tmpl']
    R=np.random.default_rng(seed); bpm=R.uniform(80,175); b=60/bpm; mel=None; u=R.random()
    if u<.4: main,mel,_=invent(R)
    else:
        L=song.kt if u<.85 else song.ch; main=L[R.integers(len(L))]
        if R.random()<.35:
            c=song.ph[R.integers(len(song.ph))]
            if c['lab'] and main['lab'] and c['lab'][1]==main['lab'][1]:
                k=(main['lab'][0]-c['lab'][0]+6)%12-6; mel=dict(notes=[(n[0],n[1],n[2]+k) for n in c['notes']])
    tr=int(R.integers(-6,6)); mj=(main['mj']+tr)%12; lab=((main['lab'][0]+tr)%12,main['lab'][1]) if main['lab'] else None
    def lay(N):
        N=[(n[0],n[1],n[2]) for n in N]; end=max(1,np.ceil(max(n[1] for n in N)/4-.05))*4; o=[];z=0
        while z*b<LEN/SR and z<400: o+=[((s+z)*b,(e+z)*b,p) for s,e,p in N if (s+z)*b<LEN/SR]; z+=end
        return o
    ce=R.choice([0,0,1])*R.uniform(-45,45); mix=np.zeros(LEN,np.float32); A=lay(main['notes'])
    if R.random()<.25: # arpeggiate
        A=[(s+i*b*.25,min(e,s+i*b*.25+b*.5),p) for i,(s,e,p) in ((int(R.integers(0,8)),a) for a in A) if s+i*b*.25<e]
    f=lambda N:([n[2]+tr for n in N],[n[0] for n in N],[n[1]-n[0] for n in N],R.uniform(.6,1,len(N)))
    if A: mix+=tone(R,*f(A[:260]),ce)*R.uniform(.5,1)
    if A and R.random()<.3: mix+=tone(R,*f([(s,e,p+12*int(R.choice([-1,1]))) for s,e,p in A[:160]]),ce)*R.uniform(.2,.6)
    if mel and mel['notes']:
        q=f(lay(mel['notes'])[:200]); mix+=tone(R,*q,ce)*R.uniform(.3,1)
    if R.random()<.7 and A: # 808 on the lowest note / root per half bar
        seq=[];st=R.choice([1,2,4])*b
        for i in range(int(LEN/SR/st)):
            on=[p for s,e,p in A if s<=i*st+.02<e]
            if on and R.random()<.85:
                p=min(on)+tr
                if R.random()<.06: p+=int(R.choice([-1,1,7,-5]))
                while p>42: p-=12
                while p<28: p+=12
                seq.append((p,i*st,st*R.uniform(.5,1)))
        if seq: mix+=bass(R,seq,ce+R.normal(0,4))*R.uniform(.4,1.3)
    if R.random()<.35: mix+=voice(R,[(mj+s)%12 for s in MAJ],ce,bpm)*R.uniform(.3,1)
    if R.random()<.4: # room
        n=int(SR*R.uniform(.2,1.2)); ir=R.normal(0,1,n)*np.exp(-np.arange(n)/n*5); ir/=np.sqrt((ir**2).sum()); L2=2**int(np.ceil(np.log2(LEN+n)))
        mix+=R.uniform(.1,.5)*np.fft.irfft(np.fft.rfft(mix,L2)*np.fft.rfft(ir,L2),L2)[:LEN].astype(np.float32)
    if R.random()<.7: mix+=drums(R,bpm)*R.uniform(.3,1.2)
    m=np.abs(mix).max()+1e-9; mix=mix/m
    if R.random()<.5: mix=np.tanh(mix*R.uniform(1,5))
    return mix.astype(np.float32),mj,lab
def feat(seed):
    try:
        x,mj,lab=song(seed); r=notegram(x); return None if r is None else (mj,lab,r[0],r[1])
    except Exception as e: return repr(e)
if __name__=='__main__':
    from concurrent.futures import ProcessPoolExecutor
    if sys.argv[1]=='drums':
        D={c:[] for c in 'kshp'}
        def dec(p): return np.frombuffer(subprocess.run(['ffmpeg','-v','error','-i',p[1].upper()+':'+p[2:],'-t','1.2','-ac','1','-ar',str(SR),'-f','f32le','-'],capture_output=True).stdout,np.float32)
        from concurrent.futures import ThreadPoolExecutor
        L=open('drums.txt',encoding='utf8').read().splitlines()
        for p,x in zip(L,ThreadPoolExecutor(6).map(dec,L)):
            if len(x)<300 or np.abs(x).max()<.01: continue
            n=os.path.basename(p).lower(); c='k' if 'kick' in n else 's' if 'snare' in n or 'clap' in n else 'h' if 'hat' in n else 'p'; D[c].append(x/np.abs(x).max())
        np.save('drums.npy',D,allow_pickle=True); print({k:len(v) for k,v in D.items()})
    else:
        a,n=int(sys.argv[2]),int(sys.argv[3]); t0=time.time()
        with ProcessPoolExecutor(int(sys.argv[4])) as ex: o=list(ex.map(feat,range(a,a+n),chunksize=8))
        e=[x for x in o if isinstance(x,str)]; o=[x for x in o if x is not None and not isinstance(x,str)]
        pickle.dump(o,open(f'ng/syn_{a}.pkl','wb')); print(len(o),'err',len(e),e[:3],round(time.time()-t0,1),'s')
