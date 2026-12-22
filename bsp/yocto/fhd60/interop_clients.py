import os,sys,subprocess,time,json,urllib.request as u,http.cookiejar
from pathlib import Path
os.environ['K7_SRT_LIBRARY']='/lib/x86_64-linux-gnu/libsrt-gnutls.so.1.4'
sys.path.insert(0,'server/stream-gateway')
from srt_io import *
op=u.build_opener(u.ProxyHandler({}),u.HTTPCookieProcessor(http.cookiejar.CookieJar()))
def post(path,data={}):
 return json.load(op.open(u.Request('http://127.0.0.1:19774/api/'+path,json.dumps(data).encode(),{'Content-Type':'application/json'}),timeout=16))
import concurrent.futures as cf
from urllib.error import HTTPError
def readstream(d):
 r=Reader(d['direct_host'],d['port'],d['key'])
 try:
  a=time.monotonic()
  buf=bytearray()
  while time.monotonic()-a<12 and len(buf)<22000000:buf.extend(r.read())
  data=subprocess.check_output(['ffprobe','-loglevel','quiet','-count_frames','-show_entries','stream=codec_name,width,height,nb_read_frames,duration','-of','json','-'],input=buf)
  streams=json.loads(data)['streams']
  print(d["route"],streams,len(buf),round(time.monotonic()-a,2))
  v=next(x for x in streams if x['codec_name']=='hevc')
  audio=next(x for x in streams if x['codec_name']=='aac')
  print(d['route'],v['width'],v['height'],v['nb_read_frames'],'AAC',audio['nb_read_frames'],flush=True)
  assert v['height']==d['height'] and int(audio['nb_read_frames'])>100 and int(v['nb_read_frames'])>90
 finally:srt.srt_close(r.fd)
tickets=[]
try:
 for step in sys.argv[1:]:
  if step=='-':
   op,t=tickets.pop()
   post('srt/close/'+t);post('logout')
  else:
   op=u.build_opener(u.ProxyHandler({}),u.HTTPCookieProcessor(http.cookiejar.CookieJar()))
   post('login',dict(line.split('=',1) for line in Path('config/private/stream-gateway/watch-login.txt').read_text().splitlines()))
   d=post('srt/open/'+step+'?v=2')
   tickets.append((op,d['id']))
  if step=="-":
   for _ in range(6):
    time.sleep(2)
    for op,t in tickets:post("srt/keep/"+t)
  print('stage',step,len(tickets),flush=True)
  peers=[]
  for op,t in tickets:peers.append(post('srt/keep/'+t))
  with cf.ThreadPoolExecutor(3) as pool:
   futures=[pool.submit(readstream,x) for x in peers]
   while any(not f.done() for f in futures):
    time.sleep(2)
    for op,t in tickets:post('srt/keep/'+t)
   for f in futures:f.result()
finally:
 for op,t in reversed(tickets):
  try:post('srt/close/'+t);post('logout')
  except HTTPError:pass
