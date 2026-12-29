# export.py out.cpp a.pt [b.pt ...]: 8-bit weights for Source/KeyPlugin/KeyNet.cpp
import sys,struct,torch,numpy as np
def pack(sd):
    out=[]
    for n in ('a1','a2','a3','oct','c1','c2','out'):
        W=sd[n+'.weight'].float().cpu().numpy(); b=sd[n+'.bias'].float().cpu().numpy()
        if n=='oct': W=W.reshape(W.shape[0],-1,1,1)
        o,i,t,p=W.shape; sc=np.abs(W).reshape(o,-1).max(1)/127+1e-12; q=np.clip(np.round(W/sc[:,None,None,None]),-127,127).astype(np.int8).tobytes()
        q+=b'\0'*(-len(q)%4); out+= [o,i,t,p]+[struct.unpack('<I',struct.pack('<f',v))[0] for v in np.concatenate([sc,b])]+list(np.frombuffer(q,'<u4'))
    return out
if __name__=='__main__':
    d=[len(sys.argv)-2]
    for f in sys.argv[2:]: d+=pack(torch.load(f,map_location='cpu'))
    L=[','.join(hex(int(v)) for v in d[i:i+16]) for i in range(0,len(d),16)]
    open(sys.argv[1],'w',newline='\n').write('#include "KeyNet.h"\n\n// Written by tools/key/export.py; not meant to be read.\nextern const unsigned int KeyNet::Weights::data[] = {\n'+',\n'.join(L)+'};\n'); print(len(d)*4//1024,'KB')
