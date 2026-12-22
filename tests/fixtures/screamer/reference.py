# Writes the reference runs of the Screamer and Super Drive tests: the two circuits from the input to the tone stage in ngspice (input and output, volts, float32 pairs at 48 kHz).
# python3 reference.py <folder>; needs ngspice and numpy
import subprocess,sys,math,os
import numpy as np
out=sys.argv[1]; os.makedirs(out,exist_ok=True)
NET='''* Screamer
.param r={d} tr={t}
Bin b 0 V = {src}
.subckt opamp p n o
G1 0 x p n 0.2
R1 x 0 500k
C1 x 0 10n
E1 o 0 x 0 1
.ends
.model DSI D(Is=2.52n N=1.752 Rs=0.568 Cjo=1p)
C1 b a1 20n
R3 a1 a2 1k
R2 a2 0 510k
E1 a3 0 a2 0 1
C2 a3 p 1u
R4 p 0 10k
R6 n l 4.7k
C5 l 0 47n
R5 n c {{51k+r}}
C4 n c 51p
D1 n c DSI
D2 c n DSI
X1 p n c opamp
R8 c q 1k
C3 q 0 220n
R9 q 0 10k
R12 q w {{20k*tr+1}}
R13 w m {{20k*(1-tr)+1}}
R11 w w2 220
C6 w2 0 220n
R10 m o3 1k
X2 q m o3 opamp
* the output's coupling capacitors as one high-pass at 10 Hz
C8 o3 h 1u
R14 h 0 15915
.options reltol=1e-5 abstol=1e-12 vntol=1e-7 method=trap interp
.ic
.control
tran {step} {stop} 0 {maxstep}
wrdata {f} v(b) v(h)
quit
.endc
.end
'''
SUPER='''* Super Drive
.param r={d} tr={t}
Bin b 0 V = {src}
.subckt opamp p n o
G1 0 x p n 0.2
R1 x 0 500k
C1 x 0 10n
E1 o 0 x 0 1
.ends
.model DSI D(Is=2.52n N=1.752 Rs=0.568 Cjo=1p)
C1 b a1 47n
R3 a1 a2 10k
R2 a2 0 470k
E1 a3 0 a2 0 1
C2 a3 p 18n
R4 p 0 100k
R6 n l 4.7k
C5 l 0 47n
R5 n c {{33k+r}}
C4 n c 47p
D1 n c DSI
D2 c d DSI
D3 d n DSI
X1 p n c opamp
R8 c q 10k
C3 q 0 15n
R12 q w {{20k*tr+1}}
R13 w m {{20k*(1-tr)+1}}
R11 w w2 470
C6 w2 0 27n
R10 m o3 10k
C7 m o3 10n
X2 q m o3 opamp
* the output's coupling capacitors as one high-pass at 18 Hz
C8 o3 h 1u
R14 h 0 8842
.options reltol=1e-5 abstol=1e-12 vntol=1e-7 method=trap interp
.ic
.control
tran {step} {stop} 0 {maxstep}
wrdata {f} v(b) v(h)
quit
.endc
.end
'''
def run(net,name,src,d,t,stop=0.25,maxstep=1.5e-6):
    f=f'{out}/{name}'
    open(f+'.cir','w').write(net.format(src=src,d=d,t=t,step=1/48000,stop=stop,maxstep=maxstep,f=f+'.dat'))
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
    # Drive is the knob 0..10: the Screamer's pot turns as its square, the Super Drive's is linear with little at its two ends
    for net,pot,pre in ((NET,lambda k:500e3*k*k,''),(SUPER,lambda k:0.7e6*k*k*(3-2*k),'super_')):
        for d,t,a in ((0,5,0.3),(4,5,0.1),(6,10,0.3),(10,2,1.0)): run(net,f'{pre}pluck_d{d}_t{t}_a{a}',pluck(a),pot(d/10),t/10,0.1)
