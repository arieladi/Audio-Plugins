import numpy as np
def peaking(f0,Q,gdb,fs):
    A=10**(gdb/40); w=2*np.pi*f0/fs; al=np.sin(w)/(2*Q)
    b=[1+al*A,-2*np.cos(w),1-al*A]; a=[1+al/A,-2*np.cos(w),1-al/A]
    return np.array(b)/a[0],np.array(a)/a[0]
def highshelf(f0,Q,gdb,fs):
    A=10**(gdb/40); w=2*np.pi*f0/fs; al=np.sin(w)/(2*Q); c=np.cos(w); sA=np.sqrt(A)
    b=[A*((A+1)+(A-1)*c+2*sA*al), -2*A*((A-1)+(A+1)*c), A*((A+1)+(A-1)*c-2*sA*al)]
    a=[(A+1)-(A-1)*c+2*sA*al, 2*((A-1)-(A+1)*c), (A+1)-(A-1)*c-2*sA*al]
    return np.array(b)/a[0],np.array(a)/a[0]
def lowshelf(f0,Q,gdb,fs):
    A=10**(gdb/40); w=2*np.pi*f0/fs; al=np.sin(w)/(2*Q); c=np.cos(w); sA=np.sqrt(A)
    b=[A*((A+1)-(A-1)*c+2*sA*al), 2*A*((A-1)-(A+1)*c), A*((A+1)-(A-1)*c-2*sA*al)]
    a=[(A+1)+(A-1)*c+2*sA*al, -2*((A-1)+(A+1)*c), (A+1)+(A-1)*c-2*sA*al]
    return np.array(b)/a[0],np.array(a)/a[0]
def hp1(fc,fs):
    w=np.tan(np.pi*fc/fs); k=1/(1+w); p=(1-w)/(1+w)
    return np.array([k,-k]),np.array([1,-p])
def lp1(fc,fs):
    w=np.tan(np.pi*fc/fs); k=w/(1+w); p=(1-w)/(1+w)
    return np.array([k,k]),np.array([1,-p])
def hp2(fc,Q,fs):
    w=2*np.pi*fc/fs; al=np.sin(w)/(2*Q); c=np.cos(w)
    b=[(1+c)/2,-(1+c),(1+c)/2]; a=[1+al,-2*c,1-al]
    return np.array(b)/a[0],np.array(a)/a[0]
def lp2(fc,Q,fs):
    w=2*np.pi*fc/fs; al=np.sin(w)/(2*Q); c=np.cos(w)
    b=[(1-c)/2,(1-c),(1-c)/2]; a=[1+al,-2*c,1-al]
    return np.array(b)/a[0],np.array(a)/a[0]
def cascade(*ba):
    b=np.array([1.0]); a=np.array([1.0])
    for bb,aa in ba: b=np.polymul(b,bb); a=np.polymul(a,aa)
    return b,a
