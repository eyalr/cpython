import sys,marshal,zlib,types,pathlib,importlib.util,os
threshold=int(sys.argv[1])
mode=sys.argv[2]
used=set(open('lazybench/profile').read().splitlines()) if mode=='profile' else set()
def fail(): raise RuntimeError
C=types.CodeType
def pack(c):
 global count,saved
 if not isinstance(c,C):return c
 if repr((c.co_filename.split('Lib/')[-1].split('third/')[-1],c.co_firstlineno,c.co_qualname)) not in used and c.co_flags&1 and not c.co_flags&(16|32|128|512) and not c.co_freevars and not c.co_name.startswith('<') and len(c.co_code)>=threshold:
  raw=marshal.dumps(c)
  if len(raw)<1<<24:
   data=zlib.compress(raw,1) if mode!='raw' else raw
   data=(len(raw) if mode!='raw' else 0).to_bytes(4,'little')+data
   doc=c.co_consts[0] if c.co_flags&0x4000000 else None
   count+=1
   return fail.__code__.replace(co_name=c.co_name,co_qualname=c.co_qualname,co_filename=c.co_filename,co_firstlineno=c.co_firstlineno,co_flags=(c.co_flags|0x10000000),co_consts=(doc,data),co_varnames=('args','kwargs'),co_nlocals=2)
 return c.replace(co_consts=tuple(map(pack,c.co_consts)))
for path in sys.argv[3:]:
 count=saved=files=0
 for f in pathlib.Path(path).rglob('*.pyc'):
  if 'test' in f.parts or 'tests' in f.parts or f.name.count('.')!=2: continue
  b=f.read_bytes()
  if b[:4]!=importlib.util.MAGIC_NUMBER: continue
  assert b[7]<64,f
  old=count
  c=pack(marshal.loads(b[16:]))
  if count>old:
   updated=b[:7]+bytes([64])+b[8:16]+marshal.dumps(c)
   saved+=len(b)-len(updated);files+=1
   tmp=f.with_suffix('.tmp')
   tmp.write_bytes(updated);tmp.replace(f)
 print(path,count,saved,files)
