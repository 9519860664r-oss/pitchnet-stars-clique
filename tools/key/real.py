import sys,json,os,subprocess,pickle,time,re
from concurrent.futures import ProcessPoolExecutor
import numpy as np
from fe import *
def loop(a):
    p,L,c=a; x=np.fromfile(c,np.int16).astype(np.float32)/32768; r=notegram(x); return (p,L,r)
def tracks(p):
    q=os.path.join(os.environ['KEY_TRACKS'],p)
    x=np.frombuffer(subprocess.run(['ffmpeg','-v','error','-i',q,'-t','300','-ac','1','-ar',str(SR),'-f','f32le','-'],capture_output=True).stdout,np.float32)
    return (p,None,notegram(x) if len(x)>SR*30 else None)
if __name__=='__main__':
    t0=time.time()
    if sys.argv[1]=='loops': it=json.load(open('index.json',encoding='utf8')); fn=loop; W=6
    else:
        seen={}
        for l in open('tracks.txt',encoding='utf8').read().splitlines():
            b=re.sub(r'^\d+\. ','',l.split('/')[-1]).lower(); seen.setdefault(b,l)
        it=list(seen.values()); fn=tracks; W=10
    with ProcessPoolExecutor(W) as ex: out=[o for o in ex.map(fn,it,chunksize=4) if o[2] is not None]
    pickle.dump(out,open('ng/%s.pkl'%sys.argv[1],'wb')); print(sys.argv[1],len(it),len(out),round(time.time()-t0),'s')
