import json,sys
for f in sys.argv[1:]:
    w=json.load(open(f))['workloads']
    print(f, len(w), 'not ok:', [x['name'] for x in w if not x.get('ok')])
