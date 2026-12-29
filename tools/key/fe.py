# Notegram: per frame the strongest spectral peaks laid on 84 semitones (C1..B7) around the beat's own tuning.
import os
for v in ('OPENBLAS_NUM_THREADS','OMP_NUM_THREADS','MKL_NUM_THREADS'): os.environ.setdefault(v,'1')
import numpy as np
SR=11025;N=8192;HOP=2048;TOP=60
WIN=(0.5-0.5*np.cos(2*np.pi*np.arange(N)/(N-1))).astype(np.float32)
K0,K1=int(35*N/SR),int(3000*N/SR)
HC=1200*np.log2(np.array([3,5,6,7,9,10.]))
def peaks(x,top=TOP):
    """t,f,m,ref"""
    n=(len(x)-N)//HOP+1
    if n<8: return None
    T=[];F=[];M=[];lev=[]
    for s in range(0,n,256):
        e=min(n,s+256); fr=np.lib.stride_tricks.sliding_window_view(x[s*HOP:(e-1)*HOP+N],N)[::HOP]*WIN
        S=np.abs(np.fft.rfft(fr,axis=1)).astype(np.float32)*(4/N)
        c=S[:,K0:K1];l=S[:,K0-1:K1-1];r=S[:,K0+1:K1+1]
        ok=(c>l)&(c>=r)&(c>S.max(1,keepdims=True)*1e-3)&(c>1e-5)
        v=np.where(ok,c,0); idx=np.argpartition(-v,top,axis=1)[:,:top]
        t=np.repeat(np.arange(e-s),top); k=idx.ravel(); g=v[t,k]>0; t,k=t[g],k[g]
        a,b,q=[np.log(z[t,k]+1e-12) for z in (l,c,r)]; d=.5*(a-q)/(a-2*b+q-1e-12)
        T.append(t+s);F.append((k+K0+d)*SR/N);M.append(np.exp(b-.25*(a-q)*d))
    t,f,m=map(np.concatenate,(T,F,M)); mx=np.zeros(n); np.maximum.at(mx,t,m); lv=np.sort(mx[mx>0])
    if len(lv)<8: return None
    return t,f,m,lv[int((len(lv)-1)*.95)],n
def tuning(t,f,m,ref):
    k=(m>ref*4e-3)&(f>75)&(f<1600); t,f,m=t[k],f[k],m[k]
    # as the C++: the 30 strongest of a frame
    o=np.lexsort((-m,t)); t,f,m=t[o],f[o],m[o]; r=np.arange(len(t))-np.searchsorted(t,t); k=r<30; t,f,m,r=t[k],f[k],m[k],r[k]
    if len(t)<20: return 0.
    w=np.sqrt(m/ref); c=1200*np.log2(f/440); u,ti=np.unique(t,return_inverse=True)
    C=np.full((len(u),30),1e9); W=np.zeros((len(u),30)); C[ti,r]=c; W[ti,r]=w
    keep=np.ones(len(t),bool)
    for h in HC:
        keep&=~((np.abs(c[:,None]-h-C[ti])<30)&(W[ti]>.6*w[:,None])).any(1)
    c,w=c[keep],w[keep]
    if len(c)<20: return 0.
    wr=lambda v:(v+50)%100-50
    b=np.bincount(np.clip(np.floor(wr(c)+50).astype(int),0,99),w,100); d=np.arange(-21,22); g=np.exp(-.5*d*d/49.)
    s=sum(g[i]*np.roll(b,-d[i]) for i in range(43)); ce=s.argmax()-49.5
    d=wr(c-ce); k=np.abs(d)<15
    return float(wr(ce+(d[k]*w[k]).sum()/max(1e-9,w[k].sum())))
def notegram(x,top=TOP):
    p=peaks(x,top)
    if p is None: return None
    t,f,m,ref,n=p; tu=tuning(t,f,m,ref); k=m>ref*2e-3; t,f,m=t[k],f[k],m[k]
    st=(1200*np.log2(f/440)-tu)/100+69-24; r=np.round(st); off=(st-r)/.5; w=np.sqrt(m/ref)*np.clip(1-off*off,0,1)
    r=r.astype(int); k=(r>=0)&(r<84); G=np.zeros((n,84),np.float32); np.add.at(G,(t[k],r[k]),w[k]); return G.astype(np.float16),tu
