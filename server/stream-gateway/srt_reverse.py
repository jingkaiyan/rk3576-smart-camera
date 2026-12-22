"""One encrypted reverse control socket. Media never shares its queue."""
import asyncio
import ctypes as c
import struct
import threading
import httpx
from srt_io import address,checked,option,srt,PBKEYLEN,PASSPHRASE,RCVTIMEO,SNDTIMEO

class Reverse:
    def __init__(self,key):
        self.lock = threading.Lock()
        self.peer = None
        self.fd = checked(srt.srt_create_socket())
        option(self.fd,50,1) # SRTO_TRANSTYPE = SRTT_FILE
        option(self.fd,PBKEYLEN,16)
        option(self.fd,PASSPHRASE,key.encode())
        checked(srt.srt_bind(self.fd,address("0.0.0.0",39880),16))
        checked(srt.srt_listen(self.fd,2))
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        while True:
            fd = srt.srt_accept(self.fd,None,None)
            if fd<0: return
            option(fd,RCVTIMEO,1500)
            option(fd,SNDTIMEO,1000)
            with self.lock:
                if self.peer is not None: srt.srt_close(self.peer)
                self.peer=fd

    def recv(self,size):
        buf=c.create_string_buffer(size)
        pos=0
        while pos<size:
            n=checked(srt.srt_recv(self.peer,c.byref(buf,pos),size-pos))
            if not n: raise OSError("EOF")
            pos+=n
        return buf.raw

    def exchange(self,msg):
        with self.lock:
            if self.peer is None: raise OSError("offline")
            try:
                data=struct.pack("!I",len(msg))+msg
                while data:
                    n=checked(srt.srt_send(self.peer,data,len(data)))
                    if not n: raise OSError("EOF")
                    data=data[n:]
                size=struct.unpack("!I",self.recv(4))[0]
                if not 0<size<=17000: raise OSError("bad length")
                return self.recv(size)
            except OSError:
                srt.srt_close(self.peer)
                self.peer=None
                raise

    async def request(self,path,arg=""):
        try:
            data=await asyncio.to_thread(self.exchange,(path+" "+arg).encode())
        except OSError as e:
            raise httpx.ConnectError("camera link unavailable") from e
        if data==b"error": raise httpx.ReadError("camera rejected operation")
        return data
