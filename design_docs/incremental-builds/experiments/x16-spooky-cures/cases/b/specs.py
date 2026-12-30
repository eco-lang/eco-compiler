import sys; sys.path[:0]=['/tmp/fix','/tmp/ic/trace/tools']
import state as S
def show(p):
    e=S.entries(p); st=S.state(e['state'])[2]
    for s in st.values():
        for x in s['specs']:
            if x['body'] and not x['name'].startswith(('String.','List.','Basics.','Platform')): print('  ',x['name'],'::',x['type'][:400])
for p in sys.argv[1:]: print(p); show(p)
