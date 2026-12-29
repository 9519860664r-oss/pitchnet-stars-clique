# the shipped pair: everything we have, no held-out folder
from tr2 import *
L,S=load(); TR=pickle.load(open('ng/tracks.pkl','rb'))
t=train(loopbank(L),synbank(S),steps=4000,log=1000,seed=1); torch.save(t.state_dict(),'ng/final_a.pt')
m=train2(loopbank(L),synbank(S),trackbank(t,TR),steps=6000,log=2000,seed=2); torch.save(m.state_dict(),'ng/final_b.pt'); print('done')
