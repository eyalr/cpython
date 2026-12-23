from pathlib import Path
for root in ['work/third','study/third']:
 for n in (1,30):
  src=''.join(f'def task{i}(x):\n'+''.join(f'    x = (x + {j}) % 13\n' for j in range(n))+'    return x\n' for i in range(1600))
  Path(root,f'body{n}.py').write_text(src)
