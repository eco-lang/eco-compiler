import sys,pickle; sys.path.insert(0,'/tmp/ic/trace/tools'); import state as S, time
t=time.time(); e=S.entries('/tmp/ic/base/project'); print({k:len(v) if hasattr(v,'__len__') else v for k,v in e.items()}); st=S.state(e['state'])[2]
sp=[x for s in st.values() for x in s['specs']]; print(len(sp), time.time()-t); x=[x for x in sp if x['body'] and 'List.map' in x['name']][0]; print({k:(v if not isinstance(v,dict) else {a:str(b)[:120] for a,b in v.items()}) for k,v in x.items()})
pickle.dump([(x['name'],x['key'],x['type'],bool(x['body'])) for x in sp],open('specs.pkl','wb'))
