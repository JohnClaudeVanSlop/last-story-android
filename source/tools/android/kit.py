# port/tools/android/kit.py: assets/kit.zip and the three programs, from the unpacked Termux packages. Only what is needed.
import sys,os,re,io,subprocess,zipfile
usr,clang,ndk,runtime,profile,out=sys.argv[1:7]
os.makedirs(out,exist_ok=True); probe=os.path.join(out,'probe.cpp'); open(probe,'w').write('#include "t60.h"\n#include "part.h"\n')
inc=[('cxx',usr+'/include/c++/v1'),('res',usr+'/lib/clang/21/include'),('arch',usr+'/include/aarch64-linux-android'),('sys',usr+'/include')]
a=[clang,'--target=aarch64-none-linux-android33','-std=c++20','-DWIIKIT_SPLIT=1','-DWIIKIT_PART=1','-march=armv8.2-a','-nostdinc','-nostdinc++']
for _,p in inc: a+=['-isystem',p]
t60=os.path.dirname(os.path.dirname(os.path.abspath(__file__)))+'/true60'
dep=subprocess.run(a+['-I',runtime,'-I',t60,'-M',probe],capture_output=True,text=True,check=True).stdout
names=[x.replace('\\ ',' ').replace('\\','/') for x in re.split(r'(?<!\\)\s+',dep.split(':',1)[1].replace('\\\n',' ')) if x and x!='\\']
z=zipfile.ZipFile(os.path.join(out,'kit.zip'),'w',zipfile.ZIP_DEFLATED,compresslevel=9); n=0
norm=lambda p:p.replace('\\','/').lower()
for f in names:
    if norm(f)==norm(probe): continue
    for k,p in inc+[('port',runtime),('port',t60)]:
        if norm(f).startswith(norm(p)+'/'): z.write(f,f'{k}/{f[len(p)+1:]}'); n+=1; break
    else: raise SystemExit('a header from elsewhere: '+f)
z.write(runtime+'/part.cpp','port/part.cpp')
have={i.filename for i in z.infolist()}                    # the compiler's own headers whole: they include each other by version
for d,_,fs in os.walk(usr+'/lib/clang/21/include'):
    for f in fs:
        q=os.path.join(d,f).replace('\\','/'); r='res/'+q[len(usr+'/lib/clang/21/include/'):]
        if r not in have and re.search(r'/(arm|std|__std|lim|float|unwind|__clang)[^/]*\.h$',q): z.write(q,r)
real={'libLLVM.so':'libLLVM.so','libclang-cpp.so':'libclang-cpp.so','libc++_shared.so':'libc++_shared.so','libffi.so':'libffi.so','libz.so.1':'libz.so.1.4','libzstd.so.1':'libzstd.so.1.6.0','libxml2.so.16':'libxml2.so.16.1.4','libiconv.so':'libiconv.so',
      'libpython3.14.so':'libpython3.14.so','libandroid-support.so':'libandroid-support.so','libbz2.so.1.0':'libbz2.so.1.0.8','liblzma.so.5':'liblzma.so.5.8.5'}
for to,f in real.items(): z.write(f'{usr}/lib/{f}','lib/'+to)
z.write(ndk+'/sysroot/usr/lib/aarch64-linux-android/33/libc.so','libc.so'); z.write(profile,'speed.profdata')
z.writestr('flags.txt',' '.join(['--driver-mode=g++','--target=aarch64-linux-android33','-std=c++20','-O2','-DNDEBUG','-DWIIKIT_SPLIT=1','-fPIC','-ffp-contract=off','-g0','-march=armv8.2-a','-mtune=cortex-a710',
 '-ffunction-sections','-fdata-sections','-fstack-protector-strong','-fvisibility=hidden','-fvisibility-inlines-hidden','-fno-exceptions' if False else '-Wno-everything','-fprofile-instr-use=@KIT@/speed.profdata','-nostdinc','-nostdinc++',
 '-isystem','@KIT@/cxx','-isystem','@KIT@/res','-isystem','@KIT@/arch','-isystem','@KIT@/sys','-I@KIT@/port','-include','@KIT@/port/t60.h'])+'\n')
# Python: its own library as one unpacked zip (read without zlib), its compiled parts, and ours: the disc reader and the translator (phone/)
std=usr+'/lib/python3.14'; b=io.BytesIO()
with zipfile.ZipFile(b,'w',zipfile.ZIP_STORED) as s:
    for d,ds,fs in os.walk(std):
        ds[:]=[x for x in ds if x not in ('test','tests','idlelib','tkinter','ensurepip','lib-dynload','site-packages','__pycache__','turtledemo','lib2to3','pydoc_data','_pyrepl','sqlite3','asyncio','unittest','curses','dbm','email','http','xmlrpc','wsgiref','venv','multiprocessing','concurrent')]
        for f in sorted(fs):
            if f.endswith('.py'): q=os.path.join(d,f).replace('\\','/'); s.write(q,q[len(std)+1:])
z.writestr('py/std.zip',b.getvalue())
for m in ('_struct','math','zlib','_bz2','_lzma','_zstd','array','binascii','_bisect','_heapq','_random','_sha2','_md5','_sha1','_hashlib','_blake2','_sha3','_hmac','_posixsubprocess','select','fcntl','_json'):
    if m!='_hashlib': z.write(f'{std}/lib-dynload/{m}.cpython-314-aarch64-linux-android.so',f'py/dyn/{m}.cpython-314-aarch64-linux-android.so')
here=os.path.dirname(os.path.abspath(__file__)); wk=os.path.dirname(runtime.rstrip('/\\')); tools=os.path.dirname(here)
for f in ('__init__','aes','cw','dol','ppc','rso','rvz','sevenz','vcdiff'): z.write(f'{wk}/{f}.py',f'py/ours/wiikit/{f}.py')
t=open(wk+'/disc.py',encoding='utf-8').read(); u,k=re.subn(r'# Public Wii common keys.*?\nCOMMON_KEYS = \{.*?\n\}\n','COMMON_KEYS = {}                       # none in the app: a .rvz holds its data decrypted\n',t,flags=re.S)
assert k==1 and not re.search(r'[0-9a-f]{32}',u); z.writestr('py/ours/wiikit/disc.py',u)
for f in sorted(os.listdir(wk+'/recomp')):
    if f.endswith('.py'): z.write(f'{wk}/recomp/{f}',f'py/ours/wiikit/recomp/{f}')
z.write(runtime+'/hooks.txt','py/ours/wiikit/runtime/hooks.txt'); z.write(here+'/phone/phone.py','py/ours/phone.py'); z.write(here+'/phone/undub.py','py/ours/undub.py'); z.write(here+'/phone/packs.py','py/ours/packs.py')
for f in ('tls-hooks','resume','called','savers'): z.write(f'{tools}/{f}.txt',f'py/ours/{f}.txt')
z.write(t60+'/patch60.py','py/ours/true60/patch60.py')         # true 60: the corrections without their reasons
z.writestr('py/ours/true60/patches.tsv',''.join('\t'.join(l.split('\t')[:2])+'\n' for l in open(t60+'/patches.tsv',encoding='utf-8').read().split('\n') if re.match(r'[0-9A-F]{8}\t',l)))
b=os.path.dirname(os.path.dirname(out.rstrip('/\\'))); z.write(b+'/names.tsv','py/ours/names.tsv')
import hashlib; z.writestr('py/ours/maindol.sha256',hashlib.sha256(open(b+'/extract/sys/main.dol','rb').read()).hexdigest()+'\n')
z.close(); os.remove(probe)
# what the game part comes from: the same in the next version of the app, and it stays as it is (Maker.current)
with zipfile.ZipFile(out+'/kit.zip') as k:
    h=hashlib.sha256()
    for i in sorted(k.infolist(),key=lambda i:i.filename):
        if i.filename in ('py/ours/phone.py','py/ours/wiikit/disc.py','py/ours/wiikit/rvz.py','py/ours/wiikit/aes.py','py/ours/undub.py','py/ours/packs.py','py/ours/wiikit/sevenz.py','py/ours/wiikit/vcdiff.py'): continue    # they read the disc
        if i.filename.startswith(('py/ours/','port/','cxx/','res/','arch/','sys/')) or i.filename in ('flags.txt','speed.profdata','lib/libLLVM.so'): h.update(i.filename.encode()+b'%08x'%i.CRC)
open(out+'/kit-stamp.txt','w',newline='').write(h.hexdigest()+'\n')
for a,b in (('clang-21','libkit_clang.so'),('lld','libkit_lld.so')): open(f'{out}/{b}','wb').write(open(f'{usr}/bin/{a}','rb').read())
print(n,'headers, kit.zip',round(os.path.getsize(out+'/kit.zip')/1e6,1),'MB')
