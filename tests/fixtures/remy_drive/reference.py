# Writes the reference runs of the Remy Drive test: the circuit from the input to the output jack in ngspice (input and output, volts, float32 pairs at 48 kHz).
# python3 reference.py <folder>; needs ngspice and numpy
import subprocess,sys,math,os
import numpy as np
out=sys.argv[1]; os.makedirs(out,exist_ok=True)
NET='''* Remy Drive
.param r={d} rt={t}
Bin b 0 V = {src}
Vcc vcc 0 9
.model DSI D(Is=2.52n N=1.752 Rs=0.568 Cjo=1p)
.model DCL D(Is=1n N=0.05)
.model JF NJF(Vto=-2.882 Beta=488.9u Lambda=3.167m Is=10f)
C3 b a 22n
R2 a 0 1meg
R1 a p 1k
C2 p 0 1n
* the LM308 with its 30 pF: an input pair that can only give 0.3 V/us, then a swing of +4.2 and -3.5 V (around its 4.5 V)
B1 0 x I = 9e-6*tanh((v(p)-v(n))/0.0517)
C1 x 0 30p
Vhi hi 0 4.2
Vlo lo 0 -3.5
Dhi x hi DCL
Dlo lo x DCL
E1 o 0 x 0 1
C7 n n1 2.2u
R7 n1 0 47
C8 n n2 4.7u
R8 n2 0 560
R9 n o {{r+1}}
C9 n o 100p
C10 o c 4.7u
R10 c d 1k
D2 d 0 DSI
D3 0 d DSI
R17 d e {{rt+1.5k}}
C11 e 0 3.3n
C12 e g 22n
R12 g 0 1meg
J1 vcc g s JF
R13 s 0 10k
C13 s out 1u
R14 out 0 100k
.options reltol=1e-5 abstol=1e-13 vntol=1e-7 method=gear interp
.control
tran {step} {stop} 0 {maxstep}
wrdata {f} v(b) v(out)
quit
.endc
.end
'''
RATE=48000
def run(name,src,d,t,stop=0.1,maxstep=5e-7):
    f=f'{out}/{name}'
    open(f+'.cir','w').write(NET.format(src=src,d=d,t=t,step=1/RATE,stop=stop,maxstep=maxstep,f=f+'.dat'))
    r=subprocess.run(['ngspice','-b',f+'.cir'],capture_output=True,text=True)
    d=np.loadtxt(f+'.dat'); x=np.stack([d[:,1],d[:,3]]).astype('<f4')
    tt=d[:,0]
    if len(tt)<stop*RATE-5 or abs(np.diff(tt)-1/RATE).max()>1e-8: print(name,'BAD',len(tt),r.stderr[-400:])
    x.T.tofile(f+'.f32'); print(name,len(tt),'out peak %.3f V'%abs(x[1]).max())
    for x in ('.cir','.dat'): os.remove(f+x)
def pluck(a,hz=110):  # a note: harmonics that fall as 1/n and die faster higher up
    s='+'.join(f'{1/n:.4f}*exp(-{4+2*n}*time)*sin({2*math.pi*hz*n*(1+0.0001*n*n)!r}*time)' for n in range(1,9))
    return f'{a}*({s})'
def taper(k): return 0.032*k if k<5 else 0.16+0.168*(k-5)  # the distortion and filter pots against their knob, 0..10
if __name__=='__main__':
    for d,t,a in ((0,0,0.3),(3,3,0.05),(6,5,0.3),(10,2,0.3),(10,8,1.0)): run(f'pluck_d{d}_f{t}_a{a}',pluck(a),100e3*taper(d),100e3*taper(t))
