# Flatten LSL5 resources into one dir: <num>.<EXT>; SCRIPT overrides SYSTEM.
import os,sys,shutil
src=sys.argv[1]; dst=sys.argv[2]
os.makedirs(dst,exist_ok=True)
keep={'V56','P56','SCR','TEX','SND','VOC','FON','CUR','PAL','PAT'}
n=0;tot=0
for d in ['SRC','SYSTEM','FONT','CURSOR','PIC','VIEW','SOUND','SCRIPT']:
    for f in sorted(os.listdir(os.path.join(src,d))):
        b,_,e=f.upper().rpartition('.')
        if e not in keep or not b.isdigit(): continue
        out=os.path.join(dst,'%d.%s'%(int(b),e))
        shutil.copyfile(os.path.join(src,d,f),out)
for f in ['VERSION','MEMORY.DRV']:
    shutil.copyfile(os.path.join(src,'SRC',f),os.path.join(dst,f))
print(len(os.listdir(dst)),'files', sum(os.path.getsize(os.path.join(dst,f)) for f in os.listdir(dst)),'bytes')
