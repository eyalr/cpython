import io
from jinja2 import Environment
from markdown_it import MarkdownIt
from pypdf import PdfWriter,PdfReader
from rich.console import Console
from rich.table import Table
from packaging.version import Version
import h11,anyio,annotated_types
env=Environment(autoescape=True)
tpl=env.from_string('{% for x in xs %}{{x|upper}} {% endfor %}')
assert tpl.render(xs=['test','two'])=='TEST TWO '
assert 'strong' in MarkdownIt().render('**x**')
s=io.BytesIO()
w=PdfWriter()
w.add_blank_page(64,96)
w.write(s)
s.seek(0)
assert len(PdfReader(s).pages)==1
out=io.StringIO()
t=Table('hello')
t.add_row(str(Version('1.2')))
Console(file=out).print(t)
assert '1.2' in out.getvalue()
assert h11.Connection(h11.CLIENT).send(h11.Request(method='GET',target='/',headers=[('host','localhost')])).startswith(b'GET')
async def task():
 await anyio.sleep(0)
 return 42
assert anyio.run(task)==42
