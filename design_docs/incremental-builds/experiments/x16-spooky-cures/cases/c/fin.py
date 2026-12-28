"""puts head, table, body and the late results into REPORT.md"""
import re
late=dict(re.findall(r'(?s)@@(\w+)@@\n(.*?)(?=\n@@|\Z)',open('/tmp/fix/c/late.md').read()))
h=open('/tmp/fix/c/head.md').read(); b=open('/tmp/fix/c/body.md').read()
s=h.replace('@@TABLE@@',late.pop('TABLE').strip()).replace('@@BODY@@',b)
for k,v in late.items():
    assert '@@'+k+'@@' in s,k; s=s.replace('@@'+k+'@@',v.strip())
assert '@@' not in s,re.findall('@@\\w+@@',s)
open('/tmp/fix/c/REPORT.md','w').write(s); print(len(s.split('\n')),'lines')
