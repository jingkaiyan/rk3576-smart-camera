#include "k7_mdns.hpp"
#include <gio/gio.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

namespace k7mdns {
namespace {
using Reply=std::unique_ptr<GVariant,decltype(&g_variant_unref)>;
Reply call(GDBusConnection* bus,const char* path,const char* iface,const char* method,
           GVariant* args,const GVariantType* reply){
    GError* error=nullptr;
    auto result=g_dbus_connection_call_sync(bus,"org.freedesktop.Avahi",path,iface,method,args,reply,
        G_DBUS_CALL_FLAGS_NO_AUTO_START,1200,nullptr,&error);
    if(error)g_error_free(error);
    return Reply(result,g_variant_unref);
}
int interface_index(const std::string& local){
    ifaddrs* head=nullptr;
    in_addr ip{};
    if(local.empty() || inet_pton(AF_INET,local.c_str(),&ip)!=1 ||
       getifaddrs(&head)!=0)return 0;
    int index=0;
    for(auto* p=head;p;p=p->ifa_next){
        if(!p->ifa_addr || p->ifa_addr->sa_family!=AF_INET || (p->ifa_flags&IFF_LOOPBACK))continue;
        if(reinterpret_cast<sockaddr_in*>(p->ifa_addr)->sin_addr.s_addr==ip.s_addr){
            index=static_cast<int>(if_nametoindex(p->ifa_name));break;
        }
    }
    freeifaddrs(head);return index;
}
constexpr auto group="org.freedesktop.Avahi.EntryGroup";
void advertise(const std::string& ip){
    const int index=interface_index(ip);
    if(index<=0)return; // Never fall back to all interfaces (especially not the tailnet).
    unsigned next=1;
    for(;;){
        GError* error=nullptr;
        auto* bus=g_bus_get_sync(G_BUS_TYPE_SYSTEM,nullptr,&error);
        if(error)g_error_free(error);
        if(bus){
            auto obj=call(bus,"/","org.freedesktop.Avahi.Server","EntryGroupNew",nullptr,G_VARIANT_TYPE("(o)"));
            if(obj){
                const char* path=nullptr;
                g_variant_get(obj.get(),"(&o)",&path);
                const std::string name=std::string("K7 camera")+(next==1?"":" ("+std::to_string(next)+")");
                // AVAHI_PROTO_INET=0. No TXT token, host pin, owner or stream address.
                auto txt=g_variant_new_array(G_VARIANT_TYPE("ay"),nullptr,0);
                auto args=g_variant_new("(iiussssq@aay)",index,0,0u,name.c_str(),"_k7-view._tcp",
                    "","",static_cast<guint>(28879),txt);
                auto added=call(bus,path,group,"AddService",args,G_VARIANT_TYPE_UNIT);
                if(added && call(bus,path,group,"Commit",nullptr,G_VARIANT_TYPE_UNIT)){
                    for(;;){
                        auto result=call(bus,path,group,"GetState",nullptr,G_VARIANT_TYPE("(i)"));
                        if(!result)break;
                        gint32 state=0;g_variant_get(result.get(),"(i)",&state);
                        if(state==3){++next;break;} // Collision: a different service uses this name.
                        if(state==4)break;
                        std::this_thread::sleep_for(std::chrono::seconds(5));
                    }
                }else if(!added){++next;}
                call(bus,path,group,"Free",nullptr,G_VARIANT_TYPE_UNIT);
            }
            g_object_unref(bus);
        }
        std::this_thread::sleep_for(std::chrono::seconds(5)); // Existing UDP discovery remains available.
    }
}
}
void start(const std::string& address){
    const char* enabled=g_getenv("K7_ENABLE_LAN_DNSSD");
    if(enabled && std::string(enabled)=="1")std::thread(advertise,address).detach();
}
}
