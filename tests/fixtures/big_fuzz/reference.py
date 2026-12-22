# Writes the reference runs of the Big Fuzz test: its whole circuit in ngspice (input and output, volts, float32 pairs at 48 kHz).
# python3 reference.py <folder>; needs ngspice and numpy
import subprocess,sys,math,os
import numpy as np
out=sys.argv[1]; os.makedirs(out,exist_ok=True)
NET='''* Big Fuzz
.param su={g} tr={t}
Bin in 0 V = {src}
V9 vcc 0 9
.model QN NPN(Is=10f Bf=590 Br=1)
.model DSI D(Is=2.52n N=1.752 Rs=0.568)
R1 in a 39k
C1 a b1 1u
R2 b1 0 47k
R4 c1 b1 470k
C2 c1 b1 470p
R3 e1 0 100
R5 vcc c1 10k
Q1 c1 b1 e1 QN
C3 c1 t 1u
Rt t w {{100k*(1-su)+1}}
Rb w y {{100k*su+1}}
R6 y 0 1k
C4 w w2 470n
R7 w2 b2 10k
R8 b2 0 100k
R10 c2 b2 470k
C5 c2 b2 470p
C6 b2 d2 1u
D1 d2 c2 DSI
D2 c2 d2 DSI
R9 e2 0 150
R11 vcc c2 10k
Q2 c2 b2 e2 QN
C7 c2 x3 470n
R12 x3 b3 10k
R13 b3 0 100k
R15 c3 b3 470k
C8 c3 b3 470p
C9 b3 d3 1u
D3 d3 c3 DSI
D4 c3 d3 DSI
R14 e3 0 150
R16 vcc c3 10k
Q3 c3 b3 e3 QN
R17 c3 lo 39k
C10 lo 0 10n
C11 c3 hi 4n
R18 hi 0 22k
Rlo lo m {{100k*tr+1}}
Rhi m hi {{100k*(1-tr)+1}}
C12 m b4 100n
R19 b4 0 100k
R20 vcc b4 430k
R21 e4 0 3.3k
R22 vcc c4 15k
Q4 c4 b4 e4 QN
C13 c4 out 100n
Rv out 0 100k
.options reltol=1e-5 abstol=1e-12 vntol=1e-7 method=trap interp
.ic
.control
{op}
tran {step} {stop} 0 {maxstep}
wrdata {f} v(in) v(out) {extra}
quit
.endc
.end
'''
def run(name,src,g,t,stop=0.25,maxstep=1.5e-6,op='',extra=''):
    f=f'{out}/{name}'
    open(f+'.cir','w').write(NET.format(src=src,g=g,t=t,step=1/48000,stop=stop,maxstep=maxstep,op=op,extra=extra,f=f+'.dat'))
    r=subprocess.run(['ngspice','-b',f+'.cir'],capture_output=True,text=True)
    d=np.loadtxt(f+'.dat'); x=np.stack([d[:,1],d[:,3]]).astype('<f4')
    tt=d[:,0]
    if len(tt)<stop*48000-5 or abs(np.diff(tt)-1/48000).max()>1e-8: print(name,'BAD',len(tt),r.stderr[-400:])
    x.T.tofile(f+'.f32'); print(name,len(tt),'out peak %.2f V'%abs(x[1]).max())
    for x in ('.cir','.dat'): os.remove(f+x)
def sine(hz,a): return f'{a}*sin({2*math.pi*hz!r}*time)'
def pluck(a,hz=110):  # a note: harmonics that fall as 1/n and die faster higher up
    s='+'.join(f'{1/n:.4f}*exp(-{4+2*n}*time)*sin({2*math.pi*hz*n*(1+0.0001*n*n)!r}*time)' for n in range(1,9))
    return f'{a}*({s})'
if __name__=='__main__':
    for g,t,a in ((0.0,0.5,0.3),(0.5,0.5,0.1),(0.7,0.2,0.3),(1.0,1.0,0.3)): run(f'pluck_s{g}_t{t}_a{a}',pluck(a),g,t,0.1)
