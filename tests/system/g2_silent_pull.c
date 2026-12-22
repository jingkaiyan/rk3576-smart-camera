#include <gst/gst.h>
#include <stdio.h>
#include <string.h>
static unsigned frames;
static gint64 begin,end;
static void got(GstElement*e,GstBuffer*b,GstPad*p,void*x){
 if(!frames){
   GstCaps*c=gst_pad_get_current_caps(p);
   GstStructure*s=gst_caps_get_structure(c,0);
   int w=0,h=0;
   gst_structure_get_int(s,"width",&w);gst_structure_get_int(s,"height",&h);
   printf("decoded=%dx%d\n",w,h);gst_caps_unref(c);
   begin=g_get_monotonic_time();
 }
 frames++;
 end=g_get_monotonic_time();
}
int main(int argc,char**argv){
 char key[90]={0};
 FILE*f=fopen("/data/k7-fhd/creds/substream.key","r");
 if(!f||!fgets(key,sizeof key,f))return 2;
 fclose(f);
 key[strcspn(key,"\r\n")]=0;
 gst_init(&argc,&argv);
 GError*err=NULL;
 GstElement*p=gst_parse_launch("srtsrc name=src uri=srt://127.0.0.1:18983 latency=120 ! tsdemux ! h265parse ! mppvideodec ! fakesink name=s sync=false signal-handoffs=true",&err);
 if(err){puts(err->message);return 2;}
 GstElement *src=gst_bin_get_by_name(GST_BIN(p),"src"), *sink=gst_bin_get_by_name(GST_BIN(p),"s");
 g_object_set(src,"passphrase",key,"pbkeylen",16,NULL);
 g_signal_connect(sink,"handoff",G_CALLBACK(got),NULL);
 gst_element_set_state(p,GST_STATE_PLAYING);
 GstBus *bus=gst_element_get_bus(p);
 GstMessage*m=gst_bus_timed_pop_filtered(bus,32*GST_SECOND,GST_MESSAGE_ERROR|GST_MESSAGE_EOS);
 gst_element_set_state(p,GST_STATE_NULL);
 int failed=m!=NULL;
 gst_object_unref(bus);
 if(m)gst_message_unref(m);
 gst_object_unref(src);gst_object_unref(sink);gst_object_unref(p);
 printf("early_exit=%d frames=%u elapsed_us=%ld fps=%.2f\n",failed,frames,end-begin,frames>1?(frames-1)*1e6/(end-begin):0);
 return failed||frames<820;
}
