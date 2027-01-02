# port/tools/android/kitundub.py KIT OUT: out of kit.py's kit.zip only what "phone look, undub, hdtex" need, for the app that has the game in it already:
# OUT/kit-undub.zip and OUT/libkit_python.so (apk.ps1 puts both in). No compiler, no translator.
import os, shutil, sys, zipfile
kit, out = sys.argv[1:3]
os.makedirs(out, exist_ok=True)
LIBS = {'lib/' + x for x in ('libpython3.14.so', 'libandroid-support.so', 'libz.so.1', 'libbz2.so.1.0', 'liblzma.so.5', 'libzstd.so.1')}
with zipfile.ZipFile(kit + '/kit.zip') as a, zipfile.ZipFile(out + '/kit-undub.zip', 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    names = [n for n in a.namelist() if n in LIBS or n == 'py/std.zip' or n.startswith('py/dyn/') or n in ('py/ours/phone.py', 'py/ours/undub.py', 'py/ours/packs.py')
             or n.startswith('py/ours/wiikit/') and n.count('/') == 3 and n.endswith('.py')]
    assert LIBS <= set(names) and {'py/std.zip', 'py/ours/undub.py', 'py/ours/packs.py', 'py/ours/wiikit/sevenz.py', 'py/ours/wiikit/vcdiff.py'} <= set(names)
    for n in names: z.writestr(n, a.read(n))
shutil.copyfile(kit + '/libkit_python.so', out + '/libkit_python.so')
print(len(names), 'files, kit-undub.zip', round(os.path.getsize(out + '/kit-undub.zip') / 1e6, 1), 'MB')
