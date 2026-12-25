# Writes the reference runs of the Metal 2 test: the circuit from the input to the level pot in ngspice (input and output, volts, float32 pairs at 48 kHz).
# python3 reference.py <folder>; needs ngspice and numpy
import subprocess,sys,math,os
import numpy as np
NET='''* Metal 2
.model DSI D(Is=2.52n N=1.752 Rs=0.568 Cjo=1p)
.model DCL D(Is=1n N=0.05)
.model QN NPN(Is=1e-14 Bf=300)
Bin b 0 V = {src}
Vcc vcc 0 9
Vm m 0 4.5
* the input buffer as a perfect one, the switch closed
C42 b g0 47n
R58 g0 0 1meg
E0 s0 0 g0 0 1
C39 s0 c1 1u ic=-4.5
R52 c1 m 100k
R47 c1 m 1meg
C33 c1 p1 15n
R43 p1 m 100k
* op amps: a gain of 1e5 at 70 Hz, then a swing of +4.0 and -3.3 V around 4.5 V
.subckt amp p n o
B1 0 x I = 1e-3*tanh((v(p)-v(n))*100)
R1 x 4 1meg
V4 4 0 4.5
C1 x 0 2n
Vh h 0 8.5
Vl l 0 1.2
Dh x h DCL
Dl l x DCL
E1 o 0 x 0 1
.ends
X3b p1 n1 o1 amp
C32 n1 o1 100p
R44 n1 o1 220k
C34 n1 a1 27n
C35 a1 b1 10n
R46 a1 e1 2.2k
R53 b1 m 47k
R54 e1 0 10k
Q10 vcc b1 e1 QN
R45 o1 q 10k
R42 q m 10k
C31 q m 47n
C29 q p2 33n
R40 p2 m 100k
X3a p2 n2 o2 amp
C28 n2 o2 47p
R51 n2 o2 {rd}
R41 n2 k2 1k
C30 k2 0 10u ic=4.5
C27 o2 k3 10u ic=4.5
R33 k3 d 2.2k
D3 d 0 DSI
D4 0 d DSI
R32 d f 10k
R31 f g 4.7k
C23 g 0 15n
C21 f p3 1u ic=-4.5
R29 p3 m 100k
X4b p3 n3 o3 amp
C22 n3 o3 47p
R30 n3 o3 3.3k
C24 n3 a4 15n
C25 a4 b4 1.5n
R34 a4 e4 1k
R36 b4 m 47k
R37 e4 0 10k
Q8 vcc b4 e4 QN
C20 n3 a5 0.22u
C17 a5 b5 47n
R27 a5 e5 470
R25 b5 m 470k
R24 e5 0 10k
Q7 vcc b5 e5 QN
R28 o3 n4 22k
X4a m n4 o4 amp
C18 n4 o4 10p
R26 n4 o4 22k
R14 o4 p5 22k
X1a p5 n5 o5 amp
C10 n5 o5 10p
R15 n5 o5 22k
RHa p5 wh {rha}
RHb wh n5 {rhb}
R61 wh t1 2.2k
C44 t1 0 10n
RLa p5 wl {rla}
RLb wl n5 {rlb}
C8 wl a6 0.22u
C9 a6 b6 47n
R12 a6 e6 2.2k
R13 b6 m 100k
X1b b6 e6 e6 amp
C11 o5 i7 1u
R38 i7 n7 47k
X2a p7 n7 o7 amp
C26 n7 o7 100p
R35 n7 o7 47k
R39 p7 m 1meg
C38 p7 w 0.1u
R50 i7 v1 330
RMa v1 wm {rma}
RMb wm v2 {rmb}
R49 v2 v3 330
C37 v3 o7 1u
X2b wm e8 e8 amp
C36 e8 r1 22n
R48 r1 w {rf}
C43 w 0 8.2n
R62 w 0 {rf}
C5 o7 out 10u
RV out 0 50k
.options reltol=1e-5 abstol=1e-12 vntol=1e-7 method=gear interp
.control
tran {step} {stop} {start} {maxstep}
wrdata {f} v(b) v(out)
quit
.endc
.end
'''
RATE=48000
def run(out,name,src,d,l,m,f,h,stop=0.15,maxstep=2e-6):  # shares of the pots' tracks, 0..1
    os.makedirs(out,exist_ok=True);p=f'{out}/{name}';pot=lambda r,x:(r*x+50,r*(1-x)+50);lead=1.0  # a second to settle before the note
    a=dict(src=src.replace('time',f'(time-{lead})').replace('GATE',f'(time>{lead} ? 1 : 0)'),rd=250e3*d+1e3,rf=50e3*(1-f)+2250,step=1/RATE,stop=lead+stop,start=lead,maxstep=maxstep,f=p+'.dat')
    for n,x in zip(('rl','rh','rm'),(l,h,m)):a[n+'a'],a[n+'b']=pot(1e5,x)
    open(p+'.cir','w').write(NET.format(**a));r=subprocess.run(['ngspice','-b',p+'.cir'],capture_output=True,text=True)
    v=np.loadtxt(p+'.dat');n=int(stop*RATE);x=np.stack([np.interp(lead+np.arange(n)/RATE,v[:,0],v[:,k]) for k in (1,3)]).astype('<f4')
    if v[-1,0]<lead+stop-1e-3:print(name,'BAD',v[-1,0],r.stderr[-400:])
    x.T.tofile(p+'.f32');print(name,n,'out peak %.3f V'%abs(x[1]).max(),flush=True)
    for e in ('.cir','.dat'):os.remove(p+e)
    return x
def pluck(a,hz=110):  # a note: harmonics that fall as 1/n and die faster higher up
    s='+'.join(f'{1/n:.4f}*exp(-{4+2*n}*time)*sin({2*math.pi*hz*n*(1+0.0001*n*n)!r}*time)' for n in range(1,9))
    return f'GATE*{a}*({s})'
if __name__=='__main__':
    from concurrent.futures import ThreadPoolExecutor
    dist=lambda k:(k/10)**2.5;tone=lambda k:.5+math.copysign(.5*(1-(1-abs(k/5-1))**3),k-5);freq=lambda k:.68+.032*k if k>5 else .168*k  # the tracks against the knobs
    A=[(0,5,5,5,5,.1),(2,5,5,5,5,.1),(3,7,3,6,6,.05),(5,4,7,3,6,.3),(8,5,5,5,5,.3)]
    list(ThreadPoolExecutor(5).map(lambda k:run(sys.argv[1],'pluck_d%d_l%d_m%d_f%d_h%d_a%g'%k,pluck(k[5]),dist(k[0]),tone(k[1]),tone(k[2]),freq(k[3]),tone(k[4]),stop=0.1,maxstep=1e-6),A))
