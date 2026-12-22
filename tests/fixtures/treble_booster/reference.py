# Writes the reference runs of the treble booster test: the pickup and the whole circuit in ngspice (input and output, volts, float32 pairs at 48 kHz).
# python3 reference.py <folder>; needs ngspice and numpy
import subprocess,sys,math,os
import numpy as np
out=sys.argv[1]; os.makedirs(out,exist_ok=True)
NET='''* Treble booster, the pot at its loudest
* The guitar: a single coil pickup, since the input of this circuit loads it
Bin in 0 V = {src}
Rg in g1 7k
Lg g1 g2 2.5
V9 vcc 0 {supply}
{model}
C1 g2 b {c1}
R1 vcc b 470k
R2 b 0 {r2}
Q1 c b e QM
Re e 0 3.9k
Ce e 0 47u
Rboost vcc c 10k
C2 c out 10n
Rload out 0 1meg
.options reltol=1e-5 abstol=1e-12 vntol=1e-7 method=trap interp
.control
tran {step} {stop} 0 {maxstep}
wrdata {f} v(in) v(out)
quit
.endc
.end
'''
# The germanium transistor is a PNP (the battery is upside down) with the capacitance found on a real pedal, kept constant (Mjc=0); the silicon one an NPN
KINDS={'ge':(-9,'.model QM PNP(Is=1u Bf=100 Br=10 Cjc=36p Mjc=0)'),'si':(9,'.model QM NPN(Is=10f Bf=200 Br=2)')}
# From 384 to 48 kHz without aliases
def decimate(v):
    n=np.arange(-512,513); h=np.sinc(n*2*21500/384000)*np.kaiser(1025,9); h/=h.sum()
    return np.convolve(np.concatenate([np.full(512,v[0]),v,np.full(512,v[-1])]),h,'valid')[::8]
def run(name,src,kind,tone=5,bias=5,stop=0.1,maxstep=1.5e-6):
    f=f'{out}/{name}'
    open(f+'.cir','w').write(NET.format(src=src,supply=KINDS[kind][0],model=KINDS[kind][1],c1=5e-9*math.exp(.36*(5-tone)),r2=68e3*math.exp((.08 if bias<5 else .2)*(bias-5)),step=1/384000,stop=stop,maxstep=maxstep,f=f+'.dat'))
    r=subprocess.run(['ngspice','-b',f+'.cir'],capture_output=True,text=True)
    d=np.loadtxt(f+'.dat'); x=np.stack([decimate(d[:,1]),decimate(d[:,3])]).astype('<f4')
    if len(d)<stop*384000-40 or abs(np.diff(d[:,0])-1/384000).max()>1e-8: print(name,'BAD',len(d),r.stderr[-400:])
    x.T.tofile(f+'.f32'); print(name,len(d),'out %.2f to %.2f V'%(x[1].min(),x[1].max()))
    for e in ('.cir','.dat'): os.remove(f+e)
def pluck(a,hz=110):  # a note: harmonics that fall as 1/n and die faster higher up
    s='+'.join(f'{1/n:.4f}*exp(-{4+2*n}*time)*sin({2*math.pi*hz*n*(1+0.0001*n*n)!r}*time)' for n in range(1,9))
    return f'{a}*({s})'
if __name__=='__main__':
    for kind in KINDS:
        run(f'{kind}_soft',pluck(0.02),kind)
        run(f'{kind}_loud',pluck(0.4),kind)
        run(f'{kind}_full',pluck(1.0),kind,tone=0)
        run(f'{kind}_b0',pluck(0.2),kind,bias=0)
        run(f'{kind}_b10',pluck(0.2),kind,tone=8,bias=10)
