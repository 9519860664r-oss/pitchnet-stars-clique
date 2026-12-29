import struct
def read(path):
    """notes [(start,end,pitch,ch,vel)] in beats"""
    d=open(path,'rb').read(); div=struct.unpack('>H',d[12:14])[0]; i=14; out=[]
    while i+8<=len(d):
        tag,L=d[i:i+4],struct.unpack('>I',d[i+4:i+8])[0]; i+=8; e=min(len(d),i+L)
        if tag!=b'MTrk': i=e; continue
        t=0; st=0; on={}; j=i
        while j<e:
            v=0
            while True:
                b=d[j]; j+=1; v=v<<7|b&127
                if b<128: break
            t+=v; b=d[j]
            if b>=128: st=b; j+=1
            if st==0xff:
                j+=1; v=0
                while True:
                    b=d[j]; j+=1; v=v<<7|b&127
                    if b<128: break
                j+=v; continue
            if st in(0xf0,0xf7):
                v=0
                while True:
                    b=d[j]; j+=1; v=v<<7|b&127
                    if b<128: break
                j+=v; continue
            h=st>>4; a=d[j]; c=d[j+1] if h not in(12,13) else 0; j+=1 if h in(12,13) else 2
            k=(a,st&15)
            if h==9 and c:
                if k in on: s,v0=on.pop(k); out.append((s/div,t/div,a,st&15,v0))
                on[k]=(t,c)
            elif h in(8,9) and k in on: s,v0=on.pop(k); out.append((s/div,t/div,a,st&15,v0))
        i=e
    return sorted(o for o in out if o[1]>o[0])
