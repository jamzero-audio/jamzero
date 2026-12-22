# Writes the reference runs of the Round Fuzz test: the pickup and the whole circuit in ngspice (input and output, volts, float32 pairs at 48 kHz).
# python3 reference.py <folder>; needs ngspice and numpy
import subprocess,sys,math,os
import numpy as np
out=sys.argv[1]; os.makedirs(out,exist_ok=True)
NET='''* Round Fuzz
* The guitar: a single coil pickup, since the input of this circuit loads it
Bin in 0 V = {src}
Rg in g1 7k
Lg g1 g2 2.5
V9 vcc 0 {supply}
{models}
C1 g2 b1 1u
R1 e2 b1 100k
R2 vcc c1 33k
Q1 c1 b1 0 Q1M
R3 c2 o1 {r3}
R4 vcc o1 470
Q2 c2 c1 e2 Q2M
Rt e2 w {{1k*(1-fz)+1}}
Rb w 0 {{1k*fz+1}}
C3 w 0 20u
C2 o1 out 10n
Rv out 0 500k
.param fz={g}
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
# The small capacitances are there for ngspice to converge with the pickup in front; the germanium pair is PNP (the battery is upside down), the silicon one NPN
KINDS={'ge':(-9,'.model Q1M PNP(Is=100n Bf=80 Br=20 Cje=10p Cjc=2p)\n.model Q2M PNP(Is=100n Bf=120 Br=20 Cje=10p Cjc=2p)',8200),'si':(9,'.model Q1M NPN(Is=10f Bf=300 Br=2 Cje=10p Cjc=2p)\n.model Q2M NPN(Is=10f Bf=300 Br=2 Cje=10p Cjc=2p)',5600)}
# From 384 to 48 kHz without aliases: the edges of the output are steeper than a sample
def decimate(v):
    n=np.arange(-512,513); h=np.sinc(n*2*21500/384000)*np.kaiser(1025,9); h/=h.sum()
    return np.convolve(np.concatenate([np.full(512,v[0]),v,np.full(512,v[-1])]),h,'valid')[::8]
def run(name,src,g,kind,stop=0.25,maxstep=1.5e-6,op='',extra='',bias=5):
    f=f'{out}/{name}'
    open(f+'.cir','w').write(NET.format(src=src,g=g,supply=KINDS[kind][0],models=KINDS[kind][1],r3=KINDS[kind][2]*math.exp(.12*(bias-5)),step=1/384000,stop=stop,maxstep=maxstep,op=op,extra=extra,f=f+'.dat'))
    r=subprocess.run(['ngspice','-b',f+'.cir'],capture_output=True,text=True)
    d=np.loadtxt(f+'.dat'); x=np.stack([decimate(d[:,1]),decimate(d[:,3])]).astype('<f4')
    tt=d[:,0]
    if len(tt)<stop*384000-40 or abs(np.diff(tt)-1/384000).max()>1e-8: print(name,'BAD',len(tt),r.stderr[-400:])
    x.T.tofile(f+'.f32'); print(name,len(tt),'out peak %.2f V'%abs(x[1]).max())
    for x in ('.cir','.dat'): os.remove(f+x)
def sine(hz,a): return f'{a}*sin({2*math.pi*hz!r}*time)'
def pluck(a,hz=110):  # a note: harmonics that fall as 1/n and die faster higher up
    s='+'.join(f'{1/n:.4f}*exp(-{4+2*n}*time)*sin({2*math.pi*hz*n*(1+0.0001*n*n)!r}*time)' for n in range(1,9))
    return f'{a}*({s})'
if __name__=='__main__':
    for kind in KINDS:
        for g,a in ((0.0,0.1),(0.6,0.05),(1.0,0.3)): run(f'{kind}_f{g}_a{a}',pluck(a),g,kind,0.1)
        for bias in (0,10): run(f'{kind}_b{bias}',pluck(0.05),0.6,kind,0.1,bias=bias)
