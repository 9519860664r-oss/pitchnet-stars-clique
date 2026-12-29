# Key network: the same weights read every transposition; 24 logits per time step.
import torch,torch.nn as nn,torch.nn.functional as F,numpy as np
class Net(nn.Module):
    def __init__(s,a=16,b=24,c=48,d=48,drop=.2):
        super().__init__()
        s.a1=nn.Conv2d(2,a,(3,13),padding=(1,6)); s.a2=nn.Conv2d(a,b,(1,13),padding=(0,6)); s.a3=nn.Conv2d(b,b,(5,5),padding=(2,2))
        s.oct=nn.Conv2d(b,c,(1,7)) # over octaves of one pitch class
        s.c1=nn.Conv2d(c,d,(3,12),padding=(1,0)); s.c2=nn.Conv2d(d,d,(5,12),padding=(2,0)); s.out=nn.Conv2d(d,3,(1,12)); s.dr=nn.Dropout2d(drop)
    def forward(s,x,mask=None): # x B,T,84 raw frames, T multiple of 4
        B,T,P=x.shape; y=x.view(B,T//4,4,P); y=torch.stack([y.mean(2),y.amax(2)],1)
        y=F.relu(s.a1(y)); y=F.relu(s.a2(y)); y=s.dr(F.relu(s.a3(y)))
        B,C,T,P=y.shape; y=y.view(B,C,T,7,12).permute(0,1,2,4,3).reshape(B,C,T*12,7); y=F.relu(s.oct(y)).view(B,-1,T,12)
        cp=lambda z:F.pad(z,(0,11,0,0),mode='circular')
        y=s.dr(F.relu(s.c1(cp(y)))); y=s.dr(F.relu(s.c2(cp(y))+y)); o=s.out(cp(y)) # B,3,T,12
        l=torch.cat([o[:,0],o[:,1]],2); w=F.softplus(o[:,2].mean(2)) # frame logits, weight
        if mask is not None: w=w*mask
        return l,w
def pool(l,w): return (l*w[...,None]).sum(1)/(w.sum(1,keepdim=True)+1e-6)
def label(root,minor): return root+12*minor
def rel(k): return (k+9)%12+12 if k<12 else (k-12+3)%12
def crop(G,n,R): # n raw frames; short pieces repeat
    T=len(G)
    if T<n: return np.concatenate([G]*(n//T+1))[:n]
    s=R.integers(0,T-n+1); return G[s:s+n]
