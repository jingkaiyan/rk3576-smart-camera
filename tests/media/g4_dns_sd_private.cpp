#include "k7_mdns.hpp"
#include <gio/gio.h>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

namespace {
unsigned created=0,added=0,committed=0,states=0;
bool valid=true;
const char* xml=R"XML(<node>
<interface name="org.freedesktop.Avahi.Server">
<method name="EntryGroupNew"><arg type="o" direction="out"/></method></interface>
<interface name="org.freedesktop.Avahi.EntryGroup">
<method name="AddService"><arg type="i" direction="in"/><arg type="i" direction="in"/>
<arg type="u" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="in"/>
<arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="q" direction="in"/>
<arg type="aay" direction="in"/></method><method name="Commit"/>
<method name="GetState"><arg type="i" direction="out"/></method><method name="Free"/>
</interface></node>)XML";
void method(GDBusConnection*,const gchar*,const gchar*,const gchar*,const gchar* m,
            GVariant* args,GDBusMethodInvocation* inv,gpointer){
    GVariant* ret=nullptr;
    if(!strcmp(m,"EntryGroupNew")){++created;ret=g_variant_new("(o)","/ProbeGroup");}
    else if(!strcmp(m,"AddService")){
        ++added;
        gint32 index,protocol;guint32 flags;guint16 port;gchar const *instance,*type,*domain,*host;
        GVariant* txt=nullptr;
        g_variant_get(args,"(iiu&s&s&s&sq@aay)",&index,&protocol,&flags,&instance,&type,&domain,&host,&port,&txt);
        valid=valid && index>0 && protocol==0 && flags==0 && std::string(type)=="_k7-view._tcp" &&
              port==28879 && std::strlen(instance)>0 && !*domain && !*host && g_variant_n_children(txt)==0;
        g_variant_unref(txt);
    }else if(!strcmp(m,"Commit")){++committed;}
    else if(!strcmp(m,"GetState")){++states;ret=g_variant_new("(i)",2);}
    g_dbus_method_invocation_return_value(inv,ret);
}
}
int main(int argc,char**argv){
    const char* address=g_getenv("DBUS_SYSTEM_BUS_ADDRESS");
    if(argc!=3 || !address || std::string(address).rfind("unix:path=/tmp/g4-",0)!=0){
        std::cerr<<"private isolated test bus required\n";return 2;}
    const bool on=std::string(argv[2])=="on";
    GError* err=nullptr;
    auto* bus=g_dbus_connection_new_for_address_sync(address,
        static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT|G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
        nullptr,nullptr,&err);
    if(!bus){std::cerr<<"private bus unavailable\n";return 3;}
    auto* grant=g_dbus_connection_call_sync(bus,"org.freedesktop.DBus","/org/freedesktop/DBus",
        "org.freedesktop.DBus","RequestName",g_variant_new("(su)","org.freedesktop.Avahi",4u),G_VARIANT_TYPE("(u)"),
        G_DBUS_CALL_FLAGS_NONE,1500,nullptr,&err);
    if(!grant)return 4;
    guint32 reply=0;g_variant_get(grant,"(u)",&reply);g_variant_unref(grant);if(reply!=1)return 5;
    auto* info=g_dbus_node_info_new_for_xml(xml,&err);if(!info)return 6;
    GDBusInterfaceVTable handlers{};handlers.method_call=method;
    if(!g_dbus_connection_register_object(bus,"/",info->interfaces[0],&handlers,nullptr,nullptr,&err) ||
       !g_dbus_connection_register_object(bus,"/ProbeGroup",info->interfaces[1],&handlers,nullptr,nullptr,&err))return 7;
    g_setenv("K7_ENABLE_LAN_DNSSD",on?"1":"0",TRUE);
    k7mdns::start(argv[1]);
    auto until=g_get_monotonic_time()+(on?2200000:400000);
    while(g_get_monotonic_time()<until && !states){g_main_context_iteration(nullptr,FALSE);g_usleep(1000);}
    bool ok=valid && (on?(created==1 && added==1 && committed==1 && states==1):!created);
    std::cout<<"mode="<<(on?"on":"off")<<" new="<<created<<" add="<<added<<" commit="<<committed
             <<" states="<<states<<" scope="<<(valid?"valid":"invalid")<<"\n";
    return ok?0:8;
}
