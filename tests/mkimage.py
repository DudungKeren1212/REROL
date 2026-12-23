import lief,struct
e=lief.ELF.parse("/mnt/user-data/uploads/libminecraftpe.so")
segs=[s for s in e.segments if str(s.type)=="SEGMENT_TYPES.LOAD" or "LOAD" in str(s.type)]
end=max(s.virtual_address+s.virtual_size for s in segs)
print("image size",hex(end))
img=bytearray(end)
info=[]
for s in segs:
    c=bytes(s.content)
    img[s.virtual_address:s.virtual_address+len(c)]=c
    f=int(s.flags) if hasattr(s.flags,'__int__') else 0
    info.append((s.virtual_address,s.virtual_size,f))
n=0
for r in e.relocations:
    if 'RELATIVE' in str(r.type):
        img[r.address:r.address+8]=struct.pack("<Q",r.addend&0xFFFFFFFFFFFFFFFF); n+=1
print("relative relocs applied",n)
open("image.bin","wb").write(img)
with open("segs.txt","w") as f:
    for va,sz,fl in info: f.write(f"{va} {sz} {fl}\n")
print(info)
