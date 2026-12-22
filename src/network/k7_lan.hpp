#pragma once
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <string>
#include <cstring>
namespace local_watch {
inline std::string lan() {
    ifaddrs* list=nullptr;
    std::string result;
    if(!getifaddrs(&list)){
        for(auto* p=list;p;p=p->ifa_next){
            if(!p->ifa_addr || p->ifa_addr->sa_family!=AF_INET ||
               (strcmp(p->ifa_name,"end0") && strcmp(p->ifa_name,"eth0")))continue;
            char address[INET_ADDRSTRLEN]{};
            if(inet_ntop(AF_INET,&reinterpret_cast<sockaddr_in*>(p->ifa_addr)->sin_addr,address,sizeof(address)))
                result=address;
        }
        freeifaddrs(list);
    }
    return result;
}
}
