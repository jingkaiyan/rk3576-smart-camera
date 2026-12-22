"""Run at the project root. Compare the gateway login signature with board verification."""
import sys, subprocess, tempfile
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'server/stream-gateway'))
from watch_server import local_grant
grant=local_grant("test-only")
with tempfile.TemporaryDirectory() as d:
    test=d+"/grant"
    subprocess.run(["g++","-Isrc/network","-std=c++17","-x","c++","-","-lcrypto","-o",test],check=True,input=b"""
#include <unistd.h>
#include "k7_local.hpp"
#include <cassert>
int main(int argc,char** argv){
    std::string grant=argv[1];
    auto now=time(nullptr);
    using local_watch::valid;
    assert(valid(grant,"test-only",now));
    assert(!valid(grant,"other",now));
    assert(!valid(grant,"test-only",now+900));
    assert(!valid(grant.substr(1),"test-only",now));
    grant[11]^=1;
    assert(!valid(grant,"test-only",now));
}
""")
    subprocess.run([test,grant],check=True)
print("grant OK")
