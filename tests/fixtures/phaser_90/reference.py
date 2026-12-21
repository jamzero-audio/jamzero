# Writes the reference runs of the Phaser 90 test: its circuit in ngspice (input and output, volts against Vref, float32 pairs at 48 kHz).
# The op amps are ideal, the gates follow the triangle the LFO makes (top = Vgs at its top), the mixer is (dry + wet) / 2 into the output's high-pass.
# python3 reference.py <folder>; needs ngspice and numpy
import subprocess,sys,math,os
import numpy as np
out=sys.argv[1]; os.makedirs(out,exist_ok=True)
VTO=-2.0; BETA=1.068e-4  # ASSUMED: the 2N5952 cuts off between -1.3 and -3.5 V; BETA puts the top corner (Vgs 0) at 1.6 kHz
NET='''* Phaser 90
Vr r 0 5.1
Bin in r V = {src}
* Input: 10k, 10 nF, 470k to Vref, buffer
Rin in a 10k
Cin a b 10n
Rbias b r 470k
Eb x r b r 1
* The gates: a triangle from the top down to top - |VTO| and back
Bg g r V = {top} - {vpp}*(1-abs(1-2*({rate}*time-floor({rate}*time))))
.model JF NJF(VTO={vto} BETA={beta} LAMBDA=0 IS=1e-16)
{stages}
{feedback}
* Mixer: dry and wet in equal parts, then the output's 50 nF into 150k
Bm m r V = (v(x)+v(y4))/2-v(r)
Co m o 50n
Ro o r 150k
.options reltol=1e-6 abstol=1e-13 vntol=1e-8 method=trap interp
.control
tran {step} {stop} 0 {maxstep}
wrdata {f} v(in,r) v(o,r)
quit
.endc
.end
'''
def stage(k,src):
    return f'''Cs{k} {src} p{k} 47n
Rs{k} p{k} r 22k
J{k} p{k} g r JF
Ri{k} {src} n{k} 10k
Rf{k} n{k} y{k} 10k
E{k} y{k} r p{k} n{k} 1e6'''
STAGES='\n'.join(stage(k,s) for k,s in ((1,'x'),(2,'y1'),(3,'y2'),(4,'y3')))
def run(name,src,block,top,rate,stop=0.3):
    f=f'{out}/{name}'
    open(f+'.cir','w').write(NET.format(src=src,top=top,vpp=-VTO,rate=rate,vto=VTO,beta=BETA,stages=STAGES,feedback='R28 y4 n1 22k' if block else '',
                                       step=1/48000,stop=stop,maxstep=2e-6,f=f+'.dat'))
    r=subprocess.run(['ngspice','-b',f+'.cir'],capture_output=True,text=True)
    d=np.loadtxt(f+'.dat'); x=np.stack([d[:,1],d[:,3]]).astype('<f4')
    tt=d[:,0]
    if len(tt)<stop*48000-5 or abs(np.diff(tt)-1/48000).max()>1e-8: print(name,'BAD',len(tt),r.stderr[-400:])
    x.T.tofile(f+'.f32'); print(name,len(tt),'out peak %.3f V'%abs(x[1]).max())
    for x in ('.cir','.dat'): os.remove(f+x)
def chord(a):  # three notes that ring, so the notches show at any moment of the sweep
    s='+'.join(f'{1/n:.4f}*exp(-{2+n}*time)*sin({2*math.pi*hz*n!r}*time)' for hz in (110,164.8,220) for n in range(1,7))
    return f'{a}*({s})/3'
if __name__=='__main__':
    run('script_t0_r4_a0.3',chord(0.3),False,0.0,4)
    run('block_t0_r4_a0.3',chord(0.3),True,0.0,4)
    run('block_t0_r4_a1.0',chord(1.0),True,0.0,4)
    run('script_t-0.5_r2_a0.3',chord(0.3),False,-0.5,2)
