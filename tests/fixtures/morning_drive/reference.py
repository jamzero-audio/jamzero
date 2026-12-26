# Writes the reference runs of the Morning Drive test: the circuit from the input to the top of the volume pot (the fourth version, as its captures show it) in ngspice (input and output, volts, float32 pairs at 48 kHz).
# python3 reference.py <folder>; needs ngspice and numpy
import subprocess,sys,math,os
import numpy as np
NET='''* Morning Drive
.model DSI D(Is=2.52n N=1.752 Rs=0.568 Cjo=1p)
.model DCL D(Is=1n N=0.05)
Bin b 0 V = {src}
* op amps around half the supply (0 here): a gain of 1e5 at 70 Hz, then their swing
.subckt amp p n o
B1 0 x I = 1e-3*tanh((v(p)-v(n))*100)
R1 x 0 1meg
C1 x 0 2n
Vh h 0 {{{up}-0.5}}
Vl l 0 {{0.5-{down}}}
Dh x h DCL
Dl l x DCL
E1 o 0 x 0 1
.ends
C1 b p1 47n
R2 p1 0 1meg
X1 p1 n1 o1 amp
C2 n1 o1 47p
R3 n1 a 10k
C4 a 0 10n
Rda n1 o1 {rda}
Rdb o1 d {rdb}
C5 d d2 100n
R5 d2 n0 12k
* the gain switch: a current gain here, less resistance with the diodes, a high-pass at the end
Vi n0 n2 0
Fi 0 n2 Vi {more}
X2 0 n2 o2 amp
R7 n2 o2 220k
R6 n2 k {r6}
D1 k k1 DSI
D2 k1 o2 DSI
D3 o2 k2 DSI
D4 k2 k DSI
{cut}
R8 o2 t1 1k
Rta t1 w {rta}
Rtb w t2 {rtb}
C6 t2 0 10n
R9 w q 6.8k
R14 q 0 100k
C8 q 0 6.8n
* the last stage as a plain gain, the high-passes around it
E7 q1 0 q 0 1
C7 q1 q2 2.7n
R15 q2 0 1meg
E8 q3 0 q2 0 5.6
C9 q3 q4 100n
R16 q4 0 41.88k
{last}
.options reltol=1e-5 abstol=1e-12 vntol=1e-7 method=gear interp
.control
tran {step} {stop} 0 {maxstep}
wrdata {f} v(b) v(out)
quit
.endc
.end
'''
RATE=48000
PARTS=dict(up=4.0,down=4.0)
def run(out,name,src,d,t,high=False,cut=False,stop=0.1,maxstep=1e-6):  # shares of the pots' tracks, 0..1
    os.makedirs(out,exist_ok=True);p=f'{out}/{name}'
    a=dict(PARTS,src=src,rda=1e5*d+1,rdb=1e5*(1-d)+1,rta=25e3*(1-t)+1,rtb=25e3*t+1,more=1.6 if high else 0,r6=400 if high else 6800,last='E9 q5 0 q4 0 1\nC12 q5 out 100n\nR17 out 0 19.894k' if high else 'E9 out 0 q4 0 1',cut='C10 n2 o2 470p' if cut else '',step=1/RATE,stop=stop,maxstep=maxstep,f=p+'.dat')
    open(p+'.cir','w').write(NET.format(**a));r=subprocess.run(['ngspice','-b',p+'.cir'],capture_output=True,text=True)
    v=np.loadtxt(p+'.dat');n=int(stop*RATE);x=np.stack([np.interp(np.arange(n)/RATE,v[:,0],v[:,k]) for k in (1,3)]).astype('<f4')
    if v[-1,0]<stop-1e-3:print(name,'BAD',v[-1,0],r.stderr[-400:])
    x.T.tofile(p+'.f32');print(name,n,'out peak %.3f V'%abs(x[1]).max(),flush=True)
    for e in ('.cir','.dat'):os.remove(p+e)
    return x
def pluck(a,hz=110):  # a note: harmonics that fall as 1/n and die faster higher up
    s='+'.join(f'{1/n:.4f}*exp(-{4+2*n}*time)*sin({2*math.pi*hz*n*(1+0.0001*n*n)!r}*time)' for n in range(1,9))
    return f'{a}*({s})'
if __name__=='__main__':
    from concurrent.futures import ThreadPoolExecutor
    A=[(2,5,0,0,.1),(5,8,0,0,.1),(5,5,0,1,.3),(8,2,0,0,.3),(10,10,0,0,.5),(3,5,1,0,.05),(9,6,1,0,.3)]  # drive, tone (linear pots), high gain, high cut, volts
    list(ThreadPoolExecutor(7).map(lambda k:run(sys.argv[1],'pluck_d%d_t%d_g%d_c%d_a%g'%k,pluck(k[4]),k[0]/10,k[1]/10,k[2],k[3],stop=0.1),A))
