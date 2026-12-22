import argparse, time, json
from weak_udp_proxy import WeakUdpProxy
parser=argparse.ArgumentParser()
parser.add_argument("client")
parser.add_argument("server")
parser.add_argument("steps")
a=parser.parse_args()
proxy=WeakUdpProxy(18890,(a.server,8890),allowed=a.client)
try:
    start=time.monotonic()
    while not proxy.client and time.monotonic()-start<150:time.sleep(.05)
    if not proxy.client:raise TimeoutError("publisher not connected")
    start=time.monotonic()
    for step in a.steps.split(','):
        mbps,delay,loss,duration=map(float,step.split(':'))
        proxy.configure(rate=mbps*1000000,delay=delay/1000,loss=loss,blackhole=not mbps)
        end=time.monotonic()+duration
        while time.monotonic()<end:
            print(json.dumps(dict(clock=time.time(),t=time.monotonic()-start,mbps=mbps,**proxy.counts)),flush=True)
            time.sleep(1)
    proxy.configure()
    time.sleep(90)
finally:
    proxy.close()

