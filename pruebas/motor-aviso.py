# Mide con el micrófono si el motor vibra. El audio se analiza en memoria y no se guarda.
import subprocess,array,math,time,threading,glob,os,fcntl,struct,sys
R=16000
def vibra(ms):
    r=subprocess.run("busctl --user call org.libilos.Voz $(busctl --user tree --list org.libilos.Voz | tail -1) org.libilos.Voz Avisar b false",shell=True,capture_output=True,text=True); print(r.stdout,r.stderr)
p=subprocess.Popen(['parecord','--raw','--format=s16le','--rate=%d'%R,'--channels=1','--latency-msec=50'],stdout=subprocess.PIPE)
def lee(s): return array.array('h',p.stdout.read(int(R*s)*2))
def pot(x,f):
    w=2*math.pi*f/R; c=2*math.cos(w); a=b=0.
    for v in x: a,b=v+c*a-b,a
    return math.sqrt(max(0,a*a+b*b-c*a*b))*2/len(x)
lee(1.0); q=lee(1.0); t=threading.Thread(target=vibra,args=(1200,)); t.start(); m=lee(.75); t.join(); p.kill()
F=[150,175,190,200,205,210,220,235,250,410,470]
print('Hz     quieto  motor'); [print('%-6d %6.1f %6.1f'%(f,max(pot(q,f+d) for d in(-2,0,2)),max(pot(m,f+d) for d in(-2,0,2)))) for f in F]
