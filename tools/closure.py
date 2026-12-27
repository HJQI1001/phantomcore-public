import os,subprocess,re,sys,shutil
args=[a for a in sys.argv[1:] if a != '--list']
list_mode='--list' in sys.argv[1:]
R=args[0].rstrip('/')
readelf=os.environ.get('LLVM_READELF') or shutil.which('llvm-readelf') or shutil.which('readelf') or '/opt/homebrew/opt/binutils/bin/readelf'
def res(p):
    for _ in range(10):
        f=R+p
        if os.path.islink(f):
            t=os.readlink(f); p=t if t.startswith('/') else os.path.normpath(os.path.join(os.path.dirname(p),t))
        else: return f if os.path.isfile(f) else None
dirs=['/system/lib64','/apex/com.android.runtime/lib64/bionic','/apex/com.android.runtime/lib64','/apex/com.android.i18n/lib64','/apex/com.android.art/lib64']
todo=['/system/bin/'+b for b in "sh toybox toolbox servicemanager service dumpsys cmd logd getprop id ps".split()]+['/apex/com.android.runtime/bin/linker64','/apex/com.android.runtime/bin/linkerconfig','/system/bin/linker64','/system/bin/bootstrap/linker64','/system/lib64/libbinder_ndk.so']
seen=set(); miss=set()
while todo:
    p=todo.pop()
    f=res(p)
    if not f: miss.add(p); continue
    if f in seen: continue
    seen.add(f)
    out=subprocess.run([readelf,'-dW',f],capture_output=True,text=True).stdout
    for n in re.findall(r'NEEDED.*\[(.*)\]',out):
        for d in dirs:
            if res(d+'/'+n): todo.append(d+'/'+n); break
        else: miss.add(n)
if list_mode:
    for f in sorted(seen):
        print(os.path.relpath(f, R))
else:
    print('closure files',len(seen),'missing',sorted(miss))
