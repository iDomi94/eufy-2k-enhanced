/* Frames stamped (almost) together must not end a recording; real clock steps must.
 *
 *   ffmpeg -f lavfi -i testsrc2=s=1920x1080:r=25 -frames:v 200 -c:v libx264 -bf 0 -g 50 \
 *          -pix_fmt yuv420p -x264-params aud=1:repeat-headers=1:scenecut=0:slices=1 in.h264
 *   cd rtsp-homekit/recording && cc -fsanitize=address,undefined -o /tmp/step tests/capture_step_test.c \
 *          recording_capture.c recording_ipc.c frame_queue.c recorder_worker.c hevc_config.c \
 *          h264_dimensions.c mp4_packets.c plain_mp4.c
 *   /tmp/step in.h264 out.mp4
 */
#include <stdio.h>
#include <stdlib.h>
#include "../recording_capture.h"
static FILE *out;
static int put(void *o,const void *p,size_t n){(void)o;return fwrite(p,1,n,out)!=n;}
static int opened(void *o,struct mp4_writer *w,const struct mp4_config *c){return mp4_begin(w,c,put,o);}
static int closed(void *o,int failed){(void)o;return failed;}
static size_t next_unit(const unsigned char *p,size_t n,size_t at){
 for(size_t i=at+4;i+5<=n;i++)if(!p[i]&&!p[i+1]&&!p[i+2]&&p[i+3]==1&&(p[i+4]&31)==9)return i;
 return n;
}
/* Offset of frame 60 and later ones from the even 45 ms grid. Returns frames written, or -failure. */
static int record(const unsigned char *p,size_t n,const int64_t *odd,unsigned count,unsigned tail,const char *name){
 static unsigned char a[RI_VIDEO_BYTES],b[RI_VIDEO_BYTES],c[RI_VIDEO_BYTES];
 struct recording_shared *s=malloc(sizeof(*s));struct recording_view v,reader;struct recording_capture capture;
 struct recorder_worker w;struct mp4_config config;int started=0,frames=0;unsigned i=0;
 if(!s||ri_init(s,sizeof(*s))||ri_bind(&v,s,sizeof(*s))||ri_bind(&reader,s,sizeof(*s))||
    ri_worker_state(&reader,RI_READY,0)||rc_init(&capture,&v,a,b,sizeof(a)))exit(2);
 if(!(out=fopen(name,"wb")))exit(2);
 for(size_t at=0;at<n;i++){
  size_t end=next_unit(p,n,at);uint64_t us=1000000+45000ull*i;
  if(i>=60&&i<60+count)us=1000000+45000ull*59+(uint64_t)odd[i-60];
  if(rc_video(&capture,p+at,end-at,us)<0){fclose(out);int r=-(int)capture.failure_reason;free(s);return r;}
  at=end;
  if(!started&&!ri_config(&reader,&config)){
   config.audio_rate=config.audio_channels=0;
   if(rw_init(&w,&reader.video,0,c,sizeof(c),0,0,&config,3600000000ull,opened,closed,0))exit(2);
   started=1;
  }
  if(started){int r;do r=rw_step(&w);while(r>0);if(r<0)exit(3);}
 }
 if(rc_finish(&capture,capture.timestamp+tail)<0){fclose(out);int e=-(int)capture.failure_reason;free(s);return e;}
 int r;do r=rw_step(&w);while(r>0);
 if(r<0||rw_finish(&w))exit(5);
 frames=(int)w.writer.sequence-1;fclose(out);free(s);return frames;
}
int main(int argc,char **argv){
 if(argc!=3)return 2;
 FILE *f=fopen(argv[1],"rb");if(!f)return 2;
 fseek(f,0,SEEK_END);size_t n=(size_t)ftell(f);rewind(f);
 unsigned char *p=malloc(n);if(!p||fread(p,1,n,f)!=n)return 2;
 fclose(f);
 static const struct {const char *name;int64_t odd[4];unsigned count,tail;int expect;} cases[]={
  {"even",{0},0,45000,200},{"7 us apart",{7},1,45000,200},{"11 us apart",{11},1,45000,200},{"12 us apart",{12},1,45000,200},
  {"same time",{0},1,45000,200},{"burst",{7,9,13,20},4,45000,200},{"stopped at the last frame",{0},0,0,200},{"3 ms early",{-3000},1,45000,200},
  {"200 ms back",{-200000},1,45000,-RC_FAILURE_TIME_ORDER}};
 int failed=0;
 for(unsigned i=0;i<sizeof(cases)/sizeof(cases[0]);i++){
  char name[1024];snprintf(name,sizeof(name),"%s.%u.mp4",argv[2],i);
  int r=record(p,n,cases[i].odd,cases[i].count,cases[i].tail,name),ok=r==cases[i].expect;
  printf("%s  %s: %d\n",ok?"ok ":"BAD",cases[i].name,r);failed|=!ok;
 }
 free(p);return failed;
}
