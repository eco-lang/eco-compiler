import importlib.util
s=importlib.util.spec_from_file_location("orig",'/tmp/rel/hunt/cases.py'); m=importlib.util.module_from_spec(s); s.loader.exec_module(m); CASES=m.CASES
for c in CASES.values(): c["config"]=dict(c.get("config",{}),mono={"lss":{"maxSetSize":1}})
