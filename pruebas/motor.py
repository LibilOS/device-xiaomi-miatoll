# Mide con el micrófono si el motor vibra. El audio se analiza en memoria y no se guarda.
import subprocess,array,math,time,threading,glob,os,fcntl,struct,sys
R=16000
def vibra(ms):
    n=[p for p in glob.glob('/sys/class/input/event*/device/name') if 'haptic' in open(p).read()][0].split('/')[4]
    f=os.open('/dev/input/'+n,os.O_RDWR); b=bytearray(struct.pack("<HhHHHHH2xHH28x",0x50,-1,0,0,0,ms,0,0xffff,0xffff)[:48]); fcntl.ioctl(f,0x40304580,b)
    os.write(f,struct.pack("<qqHHi",0,0,0x15,struct.unpack_from("<h",b,2)[0],1)); time.sleep(ms/1000+.1); os.close(f)
p=subprocess.Popen(['parecord','--raw','--format=s16le','--rate=%d'%R,'--channels=1','--latency-msec=50'],stdout=subprocess.PIPE)
def lee(s): return array.array('h',p.stdout.read(int(R*s)*2))
def pot(x,f):
    w=2*math.pi*f/R; c=2*math.cos(w); a=b=0.
    for v in x: a,b=v+c*a-b,a
    return math.sqrt(max(0,a*a+b*b-c*a*b))*2/len(x)
lee(1.0); q=lee(1.0); t=threading.Thread(target=vibra,args=(1200,)); t.start(); lee(.35); m=lee(.8); t.join(); p.kill()
F=[150,175,190,200,205,210,220,235,250,410,470]
print('Hz     quieto  motor'); [print('%-6d %6.1f %6.1f'%(f,max(pot(q,f+d) for d in(-2,0,2)),max(pot(m,f+d) for d in(-2,0,2)))) for f in F]
