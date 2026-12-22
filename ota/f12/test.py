from card import record
import subprocess as sp
bad=bytes(512)
pairs=[(bad,bad,-1),(record(0,9),record(1,9),-1)]
for i in range(4):
 a=record(i,42)
 b=record((i+1)%4,41)
 pairs.extend([(a,b,i),(b,a,i),(a,bad,i),(bad,a,i)])
 for j in range(512):
    x=bytearray(a)
    x[j]^=1
    pairs.append((x,b,(i+1)%4))
result=sp.check_output(['build/f12/test'],input=b''.join(a+b for a,b,c in pairs))
assert list(map(int,result.split()))==[c for a,b,c in pairs]
print(len(pairs),'passed')
