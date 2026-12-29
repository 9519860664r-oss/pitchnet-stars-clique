# price of a key change: pieces with one key, and the same with a real change in the middle
from tr2 import *
FF=[int(x) for x in sys.argv[1].split(',')]; L,S=load(); fold=[zlib.crc32(os.path.dirname(a[0]).encode())%5 for a in L]
no=lambda k:k if k<12 else (k-12+3)%12
N=np.array([no(k) for k in range(24)]); D=(N[None]-N[:,None])%12
def nets(f): 
    o=[]
    for t in 'fg':
        if os.path.exists(f'ng/{t}{f}.pt'): m=Net().cuda(); m.load_state_dict(torch.load(f'ng/{t}{f}.pt')); o.append(m.eval())
    return o
@torch.no_grad()
def steps(ms,G):
    G=np.asarray(G,np.float32); G=G[:len(G)//4*4]; r=[m(torch.from_numpy(G)[None].cuda()) for m in ms]
    W=sum(w for l,w in r)[0]; l=sum(l*w[...,None] for l,w in r)[0]/W[:,None]; return l.log_softmax(1).cpu().numpy(),(W/W.mean()).clamp(max=2).cpu().numpy()
def vit(l,w,P): # P[j,k] price from j to k
    b=w[0]*l[0]; came=[]
    for t in range(1,len(l)):
        q=b[:,None]-P; j=q.argmax(0); b=q[j,np.arange(24)]+w[t]*l[t]; came.append(j)
    k=b.argmax(); p=[k]
    for j in came[::-1]: k=j[k]; p.append(k)
    return np.array(p[::-1])
def prices(far,near,):
    P=np.full((24,24),far,float); P[(D==5)|(D==7)]=near
    for r in range(12): P[r,12+r]=P[12+r,r]=near
    P[D==0]=1e9; np.fill_diagonal(P,0); return P
def tile(G,n): G=np.asarray(G); return np.concatenate([G]*(n//len(G)+1))[:n]
def parts(p): c=np.flatnonzero(np.diff(p))+1; return [0,*c],[p[0],*p[c]]
R=np.random.default_rng(5); one=[];two=[];sy=[]
for f in FF:
    ms=nets(f); te=[a for a,g in zip(L,fold) if g==f and len(a[3])>=24]
    for a in te: one.append((steps(ms,tile(a[3],int(R.integers(160,480)))),label(a[1],a[2])))
    for a in te:
        n,n2=[int(x)//4*4 for x in R.integers(100,320,2)]; mode=R.random()
        if mode<.5: s=int(R.choice([1,2,3,-1,-2,5])); G2=np.roll(np.asarray(a[3]),s,1); k2=(a[1]+s)%12+12*a[2]
        else: c=te[int(R.integers(len(te)))]; G2=c[3]; k2=label(c[1],c[2])
        k1=label(a[1],a[2])
        if no(k1)==no(k2): continue
        two.append((steps(ms,np.concatenate([tile(a[3],n),tile(G2,n2)])),k1,k2,n//4))
TR=pickle.load(open('ng/tracks.pkl','rb')); ms=nets(FF[0]); tracks=[steps(ms,r[0]) for p,_,r in TR[::6] if len(r[0])>=100]
lens=np.array([len(x[0]) for x in tracks])*.743/60; print('one',len(one),'two',len(two),'tracks',len(tracks),'min',round(np.median(lens),1))
for far,near in ((35,50),(35,70),(45,60),(50,75),(60,90),(80,110)):
    P=prices(far,near); q=[parts(vit(*x[0],P)) for x in one]; fa=np.mean([len(c)>1 for c,_ in q])
    ok=both=0
    for x,k1,k2,cut in two:
        c,k=parts(vit(*x,P)); hit=[i for i in range(1,len(c)) if abs(c[i]-cut)*.743<=4]; ok+=bool(hit); both+=len(c)==2 and bool(hit)
    v=[len(parts(vit(*x,P))[0]) for x in tracks]
    print(far,near,'false change %.3f'%fa,'change found %.3f'%(ok/len(two)),'exactly it %.3f'%(both/len(two)),'tracks with changes %.2f mean %.2f'%(np.mean(np.array(v)>1),np.mean(v)),flush=True)
