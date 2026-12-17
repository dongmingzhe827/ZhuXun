"""Gallery self-retrieval and guided visit probes through the HTTP boundary."""
import sys,json,http.client,urllib.parse,time
from pathlib import Path
here=Path(__file__).resolve().parent
port=int(sys.argv[1]) if len(sys.argv)>1 else 18761
out=Path(sys.argv[2]) if len(sys.argv)>2 else Path('road-test.json')
def api(route,params,body=None):
    conn=http.client.HTTPConnection("127.0.0.1",port,timeout=60)
    try:
        t=time.perf_counter()
        conn.request("POST" if body else "GET","/api/"+route+"?"+urllib.parse.urlencode(params),body)
        res=conn.getresponse()
        data=json.loads(res.read())
        assert res.status==200,data
        return data,round((time.perf_counter()-t)*1000,2)
    finally:conn.close()
rows=[]
for target in (1,2,3,5):
    pixels=(here.parent/f"data/photos/{target}.jpg").read_bytes()
    for gps in (0,1):
        data,ms=api("search",dict(gps=gps,radius=2),pixels)
        hits=data['items']
        top=[r['id'] for r in hits]
        rank=1+top.index(target) if target in top else None
        rows.append(dict(target=target,gps_enabled=gps,origin=data['origin'],rank=rank,
                         first=hits[0]['name'] if hits else None,latency_ms=ms,ranking=top,tags=data['tags']))
        print(target,gps,rank,rows[-1]['first'])
dossier=[]
for place,q in [(3,"惠吉门是什么建筑风格？"),(5,"三元阁有什么文化背景？"),(3,"附近还有哪些同风格的建筑推荐？"),(5,"附近还有哪些同风格的建筑推荐？"),(3,"惠吉门门票多少钱？"),(5,"三元阁是什么年代的？"),(9,"这里采用什么建筑结构？")]:
    data,elapsed=api('ask',dict(id=place,q=q,radius=2))
    print(data['mode'],q,data['answer'])
    dossier.append(dict(id=place,q=q,elapsed_ms=elapsed,answer=data['answer'],sources=data['sources'],mode=data['mode'],tokens=data['tokens'],recommendations=[r["name"] for r in data['related']]))
assert '砖木' in dossier[0]['answer']
assert '魁星' in dossier[1]['answer']
assert not dossier[2]['recommendations']
assert dossier[3]['recommendations']==['长汀县文庙']
assert dossier[4]['mode']=='refused'
assert '弘治' in dossier[5]['answer']
assert '抬梁' in dossier[6]['answer']
out.write_text(json.dumps(dict(photos=rows,checks=dossier),ensure_ascii=False,indent=2),encoding='utf8')
