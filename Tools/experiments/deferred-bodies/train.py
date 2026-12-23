import sys
used=set()
def call(f,event,arg):
 if event=='call':
  co=f.f_code
  used.add((co.co_filename.split('/Lib/')[-1].split('/third/')[-1],co.co_firstlineno,co.co_qualname))
sys.setprofile(call)
import json,logging,subprocess,pathlib,typing,re,asyncio,urllib.request,dataclasses,enum,inspect
import rich.console,anyio,packaging.metadata,h11,markdown_it,jinja2,pypdf,annotated_types
sys.setprofile(None)
with open('lazybench/profile','w') as out:
 for x in sorted(used):print(repr(x),file=out)
