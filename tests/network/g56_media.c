// On-board only. SRT localhost or a temporary silent HEVC recording.
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
static int width,height,corrupt;
static unsigned frames;
static gint64 start,end;
static void got(GstElement *e,GstBuffer *b,GstPad *pad,gpointer unused){
    if(!frames){
        GstCaps *caps=gst_pad_get_current_caps(pad);
        GstStructure *s=gst_caps_get_structure(caps,0);
        gst_structure_get_int(s,"width",&width);
        gst_structure_get_int(s,"height",&height);
        gst_caps_unref(caps);
        start=g_get_monotonic_time();
    }
    ++frames;
    corrupt+=GST_BUFFER_FLAG_IS_SET(b,GST_BUFFER_FLAG_CORRUPTED);
    end=g_get_monotonic_time();
}
int main(int argc,char **argv){
    alarm(46);
    gst_init(&argc,&argv);
    int file=argc==2;
    GError *error=NULL;
    GstElement *p=gst_parse_launch(file?
        "filesrc name=src ! qtdemux ! h265parse ! mppvideodec ! fakesink name=s sync=false signal-handoffs=true":
        "srtsrc name=src uri=srt://127.0.0.1:18982 latency=120 ! tsdemux ! h265parse ! mppvideodec ! fakesink name=s sync=false signal-handoffs=true",&error);
    if(!p||error)return 2;
    GstElement *src=gst_bin_get_by_name(GST_BIN(p),"src"),*sink=gst_bin_get_by_name(GST_BIN(p),"s");
    if(file)g_object_set(src,"location",argv[1],NULL);
    else{
        char key[90]={0};
        FILE *f=fopen("/data/k7-fhd/creds/substream.key","r");
        if(!f||!fgets(key,sizeof key,f))return 3;
        fclose(f);
        key[strcspn(key,"\r\n")]=0;
        g_object_set(src,"passphrase",key,"pbkeylen",16,NULL);
    }
    g_signal_connect(sink,"handoff",G_CALLBACK(got),NULL);
    gst_element_set_state(p,GST_STATE_PLAYING);
    GstBus *bus=gst_element_get_bus(p);
    GstMessage *m=gst_bus_timed_pop_filtered(bus,32*GST_SECOND,GST_MESSAGE_ERROR|GST_MESSAGE_EOS);
    gst_element_set_state(p,GST_STATE_NULL);
    int eos=m&&GST_MESSAGE_TYPE(m)==GST_MESSAGE_EOS;
    double fps=end>start?(frames-1)*1e6/(end-start):0;
    printf("decoded=%dx%d frames=%u corrupt=%d EOS=%d live_fps=%.2f\n",width,height,frames,corrupt,eos,file?0:fps);
    int fail=corrupt||(file?(!eos||frames<150||width!=1920||height!=1080):
        (m!=NULL||frames<820||fps<28||width!=1280||height!=720));
    if(m)gst_message_unref(m);
    gst_object_unref(bus);gst_object_unref(src);gst_object_unref(sink);gst_object_unref(p);
    return fail;
}
