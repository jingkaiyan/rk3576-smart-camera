"""Forward x11vnc authenticated input to the active Qt process."""
import os
import socket
import sys
from pathlib import Path
path=Path(os.environ['RKROBOT_DRM_REMOTE_DIR'])/'input.sock'
with socket.socket(socket.AF_UNIX,socket.SOCK_DGRAM) as channel:
 for line in sys.stdin.buffer:
  if len(line)>255 or not line.startswith((b'Pointer ',b'Keysym ')):continue
  try:channel.sendto(line,str(path))
  except (FileNotFoundError,ConnectionRefusedError):continue
