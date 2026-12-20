# Writes the reference runs of the Centaur test: its whole circuit in ngspice (input and output, volts, float32 pairs at 48 kHz).
# python3 reference.py <folder>; needs ngspice and numpy
import subprocess,sys,math,os
import numpy as np
out=sys.argv[1]; os.makedirs(out,exist_ok=True)
NET='''* Centaur
.param g={g} tr={t}
Bin b 0 V = {src}
.subckt opamp p n o hi=3 lo=-3
G1 0 x p n 0.2
R1 x 0 500k
C1 x 0 10n
B2 x 0 I = V(x)>{{hi}} ? 10*(V(x)-{{hi}}) : (V(x)<{{lo}} ? 10*(V(x)-{{lo}}) : 0)
E1 o 0 x 0 1
.ends
.model DGE D(Is=2.6u N=1.6 Rs=6.5 Cjo=1p)
C3 b n3 100n
R6 n3 n4 10k
C5 n3 n4 68n
Rg1 n4 0 {{100k*g+1}}
R7 n3 n13 1.5k
C16 n13 0 1u
R24 n13 s 15k
R5 b w 5.1k
C4 b w 68n
R8 w 0 1.5k
C6 w w2 390n
R9 w2 0 1k
Rt w y {{100k*g+1}}
Rb y 0 {{100k*(1-g)+1}}
R17 y s 27k
R18 y y2 12k
C12 y2 s 27n
R15 y y3 22k
C11 y3 m 2.2n
R10 a1 a2 {{2k+100k*(1-g)}}
Rz a1 0 1m
R11 a2 a3 15k
C7 a2 a3 180n
R12 a3 o1 422k
C8 a3 o1 390p
X1 n4 a3 o1 opamp hi=2.8 lo=-3.6
C9 o1 c1 1u
R13 c1 d 1k
D2 d 0 DGE
D3 0 d DGE
C10 d m 1u
R16 m s 47k
R20 s o2 392k
C13 s o2 820p
X2 0 s o2 opamp hi=10.2 lo=-11.6
R22 o2 q 100k
R21 o2 q1 {{1.8k+10k*(1-tr)}}
R23 q1 o3 {{4.7k+10k*tr}}
C14 q q1 3.9n
R241 q o3 100k
X3 0 q o3 opamp hi=10.2 lo=-11.6
.options reltol=1e-5 abstol=1e-11 vntol=1e-7 method=trap interp
.ic
.control
tran {step} {stop} 0 {maxstep}
wrdata {f} v(b) v(o3)
quit
.endc
.end
'''
def run(name,src,g,t,stop=0.25,maxstep=1.5e-6):
    f=f'{out}/{name}'
    open(f+'.cir','w').write(NET.format(src=src,g=g,t=t,step=1/48000,stop=stop,maxstep=maxstep,f=f+'.dat'))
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
    for g,t,a in ((0.0,0.5,0.3),(0.4,0.5,0.3),(0.5,1.0,0.1),(1.0,0.5,1.0)): run(f'pluck_g{g}_t{t}_a{a}',pluck(a),g,t,0.1)
