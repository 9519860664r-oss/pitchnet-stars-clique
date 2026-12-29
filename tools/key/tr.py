# All notegrams live on the GPU; crops and augmentation are done there.
import sys,pickle,time,zlib,os,numpy as np,torch,glob
from collections import Counter
from net import *
torch.backends.cudnn.benchmark=False
def tgt(lab,mj):
    t=np.zeros(24,np.float32)
    if lab is None: t[mj]=.5; t[12+(mj+9)%12]=.5
    else: k=label(*lab); t[k]=.93; t[rel(k)]=.07
    return t
def load():
    L=[(p,int(l[0]),int(l[1]),np.asarray(r[0])) for p,l,r in pickle.load(open('ng/loops.pkl','rb'))]
    S=[x for f in sorted(glob.glob('ng/syn_*.pkl')) for x in pickle.load(open(f,'rb'))]
    return L,S
class Bank:
    def __init__(s,Gs,Y,w=None):
        s.n=torch.tensor([len(g) for g in Gs]).cuda(); s.off=torch.cumsum(s.n,0)-s.n
        s.G=torch.from_numpy(np.concatenate(Gs).astype(np.float16)).cuda(); s.Y=torch.from_numpy(np.array(Y,np.float32)).cuda()
        s.w=torch.ones(len(Gs)).cuda() if w is None else torch.tensor(np.array(w,np.float32)).cuda()
    def take(s,b,n):
        i=torch.multinomial(s.w,b,replacement=True); N=s.n[i]; st=(torch.rand(b).cuda()*(N-n).clamp_min(0).add(1)).long()
        t=(st[:,None]+torch.arange(n).cuda()[None])%N[:,None]; return s.G[s.off[i][:,None]+t].float(),s.Y[i]
def augment(x,y):
    B,T,P=x.shape; r=lambda *s:torch.rand(*s).cuda()
    k=torch.randint(-6,6,(B,)).cuda(); idx=torch.arange(84).cuda()[None]-k[:,None]; ok=(idx>=0)&(idx<84)
    x=x.gather(2,idx.clamp(0,83)[:,None].expand(B,T,84))*ok[:,None]
    j=(torch.arange(12).cuda()[None]-k[:,None])%12; y=torch.cat([y[:,:12].gather(1,j),y[:,12:].gather(1,j)],1)
    x=x*(1+.25*torch.randn(B,1,1).cuda()*torch.linspace(-1,1,84).cuda()).clamp_min(.2)
    x=x*(r(B,T,P)>.08*r(B,1,1)*(r(B,1,1)<.3))
    e=.25*r(B,1,1)*(r(B,1,1)<.3); s=torch.where(r(B,1,1)<.5,F.pad(x[...,1:],(0,1)),F.pad(x[...,:-1],(1,0))); x=x*(1-e)+e*s
    cut=(5+25*r(B,1,1))*(r(B,1,1)<.25); x=x*(torch.arange(84).cuda()>=cut)
    x=x+(r(B,T,P)<.02*r(B,1,1))*r(B,T,P)*.6*r(B,1,1) # stray partials
    return x*(.7+.6*r(B,1,1)),y
def packw(L):
    pk=[os.path.dirname(a[0]) for a in L]; c=Counter(pk); return [c[p]**-.5 for p in pk]
def loopbank(L): return Bank([a[3] for a in L],[tgt((a[1],a[2]),0) for a in L],packw(L))
def synbank(S): return Bank([s[2] for s in S],[tgt(s[1],s[0]) for s in S])
def train(BL,BS,BV=None,steps=6000,bs=96,lr=2e-3,seed=0,pl=.45,pv=0.,q=.7,log=1000,net=None,**kw):
    R=np.random.default_rng(seed); torch.manual_seed(seed); m=(net or Net(**kw)).cuda(); o=torch.optim.AdamW(m.parameters(),lr,weight_decay=1e-2)
    sch=torch.optim.lr_scheduler.OneCycleLR(o,lr,steps,pct_start=.1); t0=time.time(); run=0; nl=int(bs*pl) if BL else 0; nv=int(bs*pv) if BV else 0
    for st in range(steps):
        n=int(R.choice([24,44,64,88,128])); X,Y=zip(*[b.take(c,n) for b,c in ((BL,nl),(BV,nv),(BS,bs-nl-nv)) if c]); x,y=augment(torch.cat(X),torch.cat(Y)); r=torch.arange(bs).cuda()<nl
        with torch.autocast('cuda',torch.float16,enabled=False): l,w=m(x)
        p=pool(l,w); lp=p.log_softmax(1); ce=-(y*lp).sum(1)
        gce=(1-(lp.exp()*y).sum(1).clamp_min(1e-6)**q)/q # noisy names count less once the notes disagree
        warm=min(1,st/(steps*.25)); ls=torch.where(r,(1-warm)*ce+warm*gce*1.3,ce)
        fr=-(y[:,None]*l.log_softmax(2)).sum(2).mean(1)
        loss=(ls+.2*torch.where(r,fr*.5,fr)).mean(); o.zero_grad(); loss.backward(); torch.nn.utils.clip_grad_norm_(m.parameters(),1.); o.step(); sch.step(); run+=loss.detach()
        if log and st%log==log-1: print(st+1,round(run.item()/log,3),round(time.time()-t0),'s',flush=True); run=0
    return m.eval()
@torch.no_grad()
def predict(m,G,maxn=1024):
    G=np.asarray(G,np.float32); n=len(G)//4*4
    if n<8: G=np.concatenate([G]*4); n=len(G)//4*4
    G=G[:n][:maxn]; l,w=m(torch.from_numpy(G)[None].cuda()); return pool(l,w)[0].softmax(0).cpu().numpy(),l[0].cpu().numpy(),w[0].cpu().numpy()
def score(P,K,name):
    P=np.array(P);K=np.array(K); mj=lambda k:np.where(k<12,k,(k-12+3)%12); a=P==K; s=mj(P)==mj(K); f=np.isin((mj(P)-mj(K))%12,[5,7])
    print(f'{name}: exact {a.mean():.3f} same notes {s.mean():.3f} fifth {f.mean():.3f} n {len(K)}',flush=True); return a.mean(),s.mean()
