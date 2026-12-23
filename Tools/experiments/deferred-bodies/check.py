import gc,sys,marshal,types,inspect,pathlib
def state(f):
 return next(x.co_flags&0x10000000 for x in gc.get_referents(f) if isinstance(x,types.CodeType))
import body30 as b
assert state(b.task1)
assert len(b.task1.__code__.co_code)==968 and not state(b.task1)
assert b.task2(10)==3 and not state(b.task2)
b.task3.__code__=(lambda x:42).__code__
assert b.task3(2)==42
print('first call, access and assignment OK')
import anyio,rich.console,packaging.metadata,h11,markdown_it,jinja2,pypdf,annotated_types
fs=[f for f in gc.get_objects() if type(f) is types.FunctionType and state(f)]
print(len(fs),'still deferred')
bad=[]
for f in fs:
 try:
  c=f.__code__
  assert not state(f)
  assert marshal.loads(marshal.dumps(c))==c
 except Exception as e: bad.append((f,e))
print('failed',len(bad),bad[:5]);assert not bad
