# SPDX-License-Identifier: Apache-2.0
# Compare what test_signal wrote with the stock library, the free one and the free one with 16-bit samples: compare.py STOCK FREE FREE16
import sys, numpy as np
L=lambda f:np.fromfile(f,np.float32).reshape(-1,2)
s,f,g=map(L, sys.argv[1:4]); n=min(map(len,(s,f,g))); s,f,g=s[:n],f[:n],g[:n]
F=lambda x:np.fft.rfft(x*np.hanning(len(x)))
a,b=s[48000:96000,0],f[48000:96000,0]; x=np.fft.irfft(np.conj(np.fft.rfft(a,1<<17))*np.fft.rfft(b,1<<17)); l=int(np.argmax(x)); print('delay of free against stock:',l if l<65536 else l-(1<<17),'samples; correlation %.4f'%(x.max()/np.sqrt((a@a)*(b@b))))
w=480; e=lambda x:20*np.log10(np.sqrt((x[:n//w*w].reshape(-1,w,2)**2).mean(1))+1e-7)
S,G,H=e(s),e(f),e(g); d=G-S
print('level in 10 ms steps, free minus stock, per second (mean / worst), left and right')
for t in range(16): r=slice(t*100+3,t*100+100); print('%2d s stock %6.1f %6.1f dB  diff %5.2f %5.2f  worst %5.2f %5.2f'%(t,S[r,0].mean(),S[r,1].mean(),d[r,0].mean(),d[r,1].mean(),abs(d[r,0]).max(),abs(d[r,1]).max()))
print('16 bit against float, worst mean difference %.2f dB'%abs((H-G)[:].reshape(-1)[S.reshape(-1)>-70].mean()),' peaks stock %.3f free %.3f'%(abs(s).max(),abs(f).max()))
