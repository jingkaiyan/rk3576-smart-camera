"""Exercise authenticated record, download and reader cleanup against SRS."""
import json
from pathlib import Path
import time
import httpx
root=Path('/srv/rk3576')
credentials=dict(line.split('=',1) for line in (root/'config/private/stream-gateway/watch-login.txt').read_text().splitlines())
with httpx.Client(base_url='http://127.0.0.1:19979',timeout=30) as client:
    response=client.post('/api/login',json=credentials);response.raise_for_status()
    status=client.get('/api/status');status.raise_for_status()
    print('profiles',status.json()['profiles'],flush=True)
    client.post('/api/recordings/stop').raise_for_status()
    response=client.post('/api/recordings/start');print('start',response.status_code,response.text,flush=True);response.raise_for_status()
    time.sleep(5)
    response=client.post('/api/recordings/stop');print('stop',response.status_code,flush=True);response.raise_for_status()
    files=client.get('/api/recordings').json()['items']
    assert files
    name=files[0]['id']; print('recording',name,files[0]['size'],flush=True)
    response=client.get('/api/recordings/'+name+'/file',headers={'Range':'bytes=0-3'})
    print('download',response.status_code,flush=True)
    assert response.status_code in (200,206)
    print('logout',client.post('/api/logout').status_code,flush=True)
