"""Small IPv4 live-message wrapper for the project's pinned libsrt 1.5.6."""
import ctypes as c
import os
import socket
import struct
import threading

srt=c.CDLL(os.environ['K7_SRT_LIBRARY'])
srt.srt_getlasterror_str.restype=c.c_char_p
srt.srt_startup()
TSBPDMODE = 22
SNDSYN, SNDTIMEO, RCVTIMEO, LATENCY, PASSPHRASE, PBKEYLEN, STREAMID = 1,13,14,23,26,27,46

def checked(result):
    if result<0:
        raise OSError(srt.srt_getlasterror_str().decode())
    return result

def address(host,port):
    return struct.pack('=H',socket.AF_INET)+struct.pack('!H',port)+socket.inet_aton(host)+bytes(8)

def option(fd,opt,value):
    if isinstance(value,int):
        value=struct.pack('=i',value)
    checked(srt.srt_setsockflag(fd,opt,value,len(value)))

def create(key,latency):
    fd=checked(srt.srt_create_socket())
    option(fd,PBKEYLEN,16)
    option(fd,PASSPHRASE,key.encode())
    option(fd,LATENCY,latency)
    return fd

class Reader:
    def __init__(self,host,port,key,stream=None,*,immediate_local=False):
        if immediate_local and (host != "127.0.0.1" or not stream):
            raise ValueError("Immediate delivery requires a local SRS stream")
        self.fd=create(key,40)
        # The uplink already paced these TS packets. Only skip the duplicate
        # clock on the same machine, never on a camera or phone network leg.
        if immediate_local:
            option(self.fd,TSBPDMODE,b"\x00")
        option(self.fd,RCVTIMEO,4000)
        if stream:
            option(self.fd,STREAMID,('#!::r=live/'+stream+',m=request').encode())
        checked(srt.srt_connect(self.fd,address(host,port),16))
        self.data=c.create_string_buffer(2048)

    def read(self):
        n=checked(srt.srt_recvmsg(self.fd,self.data,len(self.data)))
        if not n: raise EOFError()
        return self.data.raw[:n]

class Incoming(Reader):
    def __init__(self,port,key):
        listener=create(key,60)
        try:
            checked(srt.srt_bind(listener,address("0.0.0.0",port),16))
            checked(srt.srt_listen(listener,1))
            self.fd=checked(srt.srt_accept(listener,None,None))
        finally:
            srt.srt_close(listener)
        option(self.fd,RCVTIMEO,4000)
        self.data=c.create_string_buffer(2048)

class Viewers:
    def __init__(self,port,key):
        # Downlink jitter and retransmissions must fit before the TS delivery deadline.
        self.fd=create(key,220)
        # Cap bursts in bytes per second. The encoded stream is not transcoded.
        option(self.fd,16,struct.pack("=q",{34610:5000000,34611:1450000,34612:660000}.get(port,3000000)))
        checked(srt.srt_bind(self.fd,address("0.0.0.0",port),16))
        checked(srt.srt_listen(self.fd,16))
        self.pending=bytearray()
        self.clients=set()
        self.lock=threading.Lock()
        threading.Thread(target=self.accept,daemon=True).start()

    def accept(self):
        while True:
            fd=checked(srt.srt_accept(self.fd,None,None))
            option(fd,SNDSYN,b'\x00')
            with self.lock:
                if len(self.clients)<16:
                    self.clients.add(fd)
                else:
                    srt.srt_close(fd)

    def send(self,data):
        self.pending.extend(data)
        while len(self.pending)>=1128:
            self._broadcast(bytes(self.pending[:1128]))
            del self.pending[:1128]

    def _broadcast(self,data):
        with self.lock:
            clients=tuple(self.clients)
        for fd in clients:
            if srt.srt_sendmsg(fd,data,len(data),-1,1)<0:
                with self.lock:
                    self.clients.discard(fd)
                srt.srt_close(fd)
