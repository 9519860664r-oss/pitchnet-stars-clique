# Second round: whole TR tracks named by the first network, and pieces that change key.
from tr import *
def trackbank(teacher,TR,keep=.6):
    Gs=[];Y=[]
    for p,_,r in TR:
        G=np.asarray(r[0]); q=predict(teacher,G)[0]
        mj=q[:12]+np.roll(q[12:],3); k=mj.argmax()
        if mj[k]<keep or len(G)<64: continue
        y=np.zeros(24,np.float32); y[k]=q[k]; y[12+(k+9)%12]=q[12+(k+9)%12]; Gs.append(G); Y.append(y/y.sum())
    print('tracks kept',len(Gs),'of',len(TR),flush=True); return Bank(Gs,Y)
def train2(BL,BS,BV,steps=5000,bs=96,lr=2e-3,seed=0,pl=.4,pv=.2,q=.7,splice=.35,log=1000,**kw):
    R=np.random.default_rng(seed); torch.manual_seed(seed); m=Net(**kw).cuda(); o=torch.optim.AdamW(m.parameters(),lr,weight_decay=1e-2)
    sch=torch.optim.lr_scheduler.OneCycleLR(o,lr,steps,pct_start=.1); t0=time.time(); run=0; nl=int(bs*pl); nv=int(bs*pv)
    ema=[p.detach().clone() for p in m.parameters()]
    ce=lambda p,y:-(y*p.log_softmax(1)).sum(1)
    def noisy(p,y,r,warm):
        c=ce(p,y); g=(1-((p.softmax(1)*y).sum(1)/y.amax(1)).clamp(1e-6,1)**q)/q
        return torch.where(r,(1-warm)*c+warm*g*1.3,c)
    for st in range(steps):
        n=int(R.choice([24,44,64,88,128,192],p=[.12,.18,.2,.2,.18,.12])); b=bs if n<192 else 64; a,v=int(b*pl),int(b*pv)
        X,Y=zip(*[k.take(c,n) for k,c in ((BL,a),(BV,v),(BS,b-a-v))]); x,y=augment(torch.cat(X),torch.cat(Y)); r=torch.arange(b).cuda()<a
        T=n//4; tt=torch.arange(T).cuda()[None]; sp=(torch.rand(b).cuda()<splice) if n>=44 else torch.zeros(b,dtype=torch.bool).cuda()
        pm=torch.randperm(b).cuda(); cut=(torch.rand(b).cuda()*(T-7)+4).long() if T>8 else torch.full((b,),T).cuda(); cut=torch.where(sp,cut,T)
        A=(tt<cut[:,None]); fine=A.repeat_interleave(4,1); shift=x[pm]; x=torch.where(fine[...,None],x,shift); y2=y[pm]; r2=r[pm]
        l,w=m(x); warm=min(1,st/(steps*.25)); Af=A.float()
        la=noisy(pool(l,w*Af),y,r,warm); lb=noisy(pool(l,w*(1-Af)),y2,r2,warm)
        lf=l.log_softmax(2); Y1=torch.where(A[...,None],y[:,None],y2[:,None]); rr=torch.where(A,r[:,None],r2[:,None]); fr=-(Y1*lf).sum(2); fr=torch.where(rr,fr*.5,fr).mean(1)
        loss=(torch.where(sp,.5*(la+lb),la)+.25*fr).mean(); o.zero_grad(); loss.backward(); torch.nn.utils.clip_grad_norm_(m.parameters(),1.); o.step(); sch.step(); run+=loss.detach()
        with torch.no_grad():
            d=min(.999,(st+1)/(st+10)); torch._foreach_lerp_(ema,list(m.parameters()),1-d)
        if log and st%log==log-1: print(st+1,round(run.item()/log,3),round(time.time()-t0),'s',flush=True); run=0
    with torch.no_grad():
        for p,e in zip(m.parameters(),ema): p.copy_(e)
    return m.eval()
