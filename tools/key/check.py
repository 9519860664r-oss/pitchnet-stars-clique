from tr2 import *
f=int(sys.argv[2]); steps=int(sys.argv[1]); tag=sys.argv[3]; kw=eval(sys.argv[4]) if len(sys.argv)>4 else {}
L,S=load(); hold=S[:300]; F=5; fold=[zlib.crc32(os.path.dirname(a[0]).encode())%F for a in L]
TR=pickle.load(open('ng/tracks.pkl','rb')); t=Net().cuda(); t.load_state_dict(torch.load(f'ng/f{f}.pt')); t.eval()
m=train2(loopbank([a for a,g in zip(L,fold) if g!=f]),synbank(S[300:]),trackbank(t,TR),steps=steps,log=steps//2,**kw)
te=[a for a,g in zip(L,fold) if g==f]; K=[label(a[1],a[2]) for a in te]
for n,mm in (('old',[t]),('new',[m]),('both',[t,m])): score([sum(predict(z,a[3])[0] for z in mm).argmax() for a in te],K,n+' loops')
h=[s for s in hold if s[1]]; KS=[label(*s[1]) for s in h]
for n,mm in (('old',t),('new',m)): score([predict(mm,s[2])[0].argmax() for s in h],KS,n+' synthetic')
torch.save(m.state_dict(),f'ng/{tag}{f}.pt')
