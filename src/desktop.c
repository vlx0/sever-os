#define _DEFAULT_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

enum { W=1024, H=768, ROWS=8 };
enum view { DESKTOP, MENU, FILES, PREVIEW, POWER };
static enum view view=MENU;
static uint8_t *frame;
static const uint8_t *menu, *pane;
struct glyph { uint16_t code; uint8_t width, mask[480]; } __attribute__((packed));
static const struct glyph *atlas;
static uint8_t *fb;
static struct fb_fix_screeninfo fix;
static struct fb_var_screeninfo var;
static int pointer_x=604, pointer_y=557, result=-1;
static const char *home="/home/guest";
static struct dirent **entries;
static int count, selected;
static char preview[1800], title[256];

static void *map_asset(const char *name, size_t size, int protection) {
    int fd=open(name,O_RDONLY);
    if(fd<0) return NULL;
    struct stat st;
    void *mapping=MAP_FAILED;
    if(fstat(fd,&st)==0 && st.st_size==(off_t)size)
        mapping=mmap(NULL,size,protection,MAP_PRIVATE,fd,0);
    close(fd);
    return mapping==MAP_FAILED ? NULL : mapping;
}
static void surface(int x,int y,int w,int h,const uint8_t *src) {
    for (int row=0;row<h;row++)
        memcpy(frame+3*((row+y)*W+x),src+row*w*3,w*3);
}
static void pixel(int x,int y,unsigned color) {
    if ((unsigned)x>=W || (unsigned)y>=H) return;
    uint8_t *p=frame+3*(y*W+x);
    p[0]=color>>16; p[1]=color>>8; p[2]=color;
}
static void rect(int x,int y,int w,int h,unsigned color) {
    for (int j=0;j<h;j++) for(int i=0;i<w;i++) pixel(x+i,y+j,color);
}
static unsigned next_char(const unsigned char **str) {
    const unsigned char *s=*str;
    unsigned c=*s++;
    if (c>=128) {
        unsigned extra=c<0xC2 ? 0 : c<0xE0 ? 1 : c<0xF0 ? 2 : c<0xF5 ? 3 : 0;
        c=extra ? c&((1u<<(6-extra))-1) : '?';
        while (extra--) {
            if ((*s&0xC0)!=0x80) {c='?';break;}
            c=(c<<6)|(*s++&63);
        }
    }
    *str=s;
    return c;
}
static void text(int x,int y,int right,const char *str,unsigned color) {
    const unsigned char *s=(const unsigned char*)str;
    while (*s && x+20<right) {
        unsigned code=next_char(&s);
        int idx=(code>=32 && code<127) ? (int)code-32 :
            (code>=0x400 && code<0x500) ? 95+(int)code-0x400 :
            code==0x2026 ? 351 : '?'-32;
        const struct glyph *g=&atlas[idx];
        for(int j=0;j<24;j++) for(int i=0;i<20;i++) {
            unsigned a=g->mask[j*20+i];
            if (!a) continue;
            uint8_t *dst=frame+3*((y+j)*W+x+i);
            for(int k=0;k<3;k++){
                unsigned fg=(color>>(16-k*8))&255;
                dst[k]=(fg*a+dst[k]*(255-a))/255;
            }
        }
        x+=g->width;
    }
}
static int visible(const struct dirent *e) { return e->d_name[0]!='.'; }
static void refresh(void) {
    for(int i=0;i<count;i++) free(entries[i]);
    free(entries); entries=NULL;
    count=scandir(".",&entries,visible,alphasort);
    if(count<0) count=0;
    selected=0;
}
static void open_files(void) {
    if (chdir(home)==0) {refresh(); view=FILES;}
}
static void back(void) {
    char path[4096];
    if(view==PREVIEW) {view=FILES; return;}
    if(getcwd(path,sizeof(path)) && strcmp(path,home) && chdir("..")==0) refresh();
    else view=DESKTOP;
}
static void open_entry(void) {
    if(!count) return;
    const char *name=entries[selected]->d_name;
    struct stat st;
    if(lstat(name,&st)<0) {refresh(); return;}
    if(S_ISDIR(st.st_mode)) {if(chdir(name)==0) refresh(); return;}
    snprintf(title,sizeof(title),"%s",name);
    snprintf(preview,sizeof(preview),"Предпросмотр недоступен.");
    if(S_ISREG(st.st_mode)) {
        int fd=open(name,O_RDONLY|O_NOFOLLOW|O_NONBLOCK);
        if(fd>=0) {
            char buf[sizeof(preview)];
            ssize_t n=read(fd,buf,sizeof(buf)-1);
            if(n>=0 && !memchr(buf,0,n)) {buf[n]=0; memcpy(preview,buf,n+1);}
            close(fd);
        }
    }
    view=PREVIEW;
}
static void file_window(void) {
    surface(166,118,692,482,pane);
    char path[4096]="";
    if(view==FILES) getcwd(path,sizeof(path));
    text(306,201,818,view==FILES ? path : title,0x17333e);
    if(view==PREVIEW) {
        rect(189,558,641,32,0xf5f7f2);
        text(193,563,817,"Esc  /  Backspace   Вернуться к файлам",0x526b72);
        char buf[sizeof(preview)];
        snprintf(buf,sizeof(buf),"%s",preview);
        char *next=buf;
        for(int line=0;line<12 && next;line++)
            text(201,262+line*24,823,strsep(&next,"\n"),0x25404a);
        return;
    }
    if(!count) text(204,270,818,"Папка пуста",0x526b72);
    int first=(selected/ROWS)*ROWS;
    for(int n=first;n<count && n<first+ROWS;n++) {
        int y=258+(n-first)*35;
        if(n==selected) rect(188,y,646,32,0xdce9dd);
        struct stat st;
        bool dir=lstat(entries[n]->d_name,&st)==0 && S_ISDIR(st.st_mode);
        text(204,y+4,694,entries[n]->d_name,0x17333e);
        text(718,y+4,831,dir ? "Папка" : "Файл",0x526b72);
    }
}
static void present(int x,int y,int width,int height,bool with_cursor) {
    // Round up both endpoints to match the framebuffer's nearest-neighbor scaling.
    unsigned x0=((uint64_t)x*var.xres+W-1)/W;
    unsigned y0=((uint64_t)y*var.yres+H-1)/H;
    unsigned x1=((uint64_t)(x+width)*var.xres+W-1)/W;
    unsigned y1=((uint64_t)(y+height)*var.yres+H-1)/H;
    if(x1>var.xres) x1=var.xres;
    if(y1>var.yres) y1=var.yres;
    unsigned bytes=(var.bits_per_pixel+7)/8;
    static const uint8_t edge[]={0x18,0x2d,0x38}, fill[]={255,255,255};
    for(unsigned sy=y0;sy<y1;sy++) {
        int row=(uint64_t)sy*H/var.yres;
        uint8_t *dest=fb+(sy+var.yoffset)*fix.line_length+(var.xoffset+x0)*bytes;
        for(unsigned sx=x0;sx<x1;sx++,dest+=bytes) {
            int col=(uint64_t)sx*W/var.xres;
            const uint8_t *p=frame+3*(row*W+col);
            if(with_cursor) {
                int dx=col-x,dy=row-y;
                if(dx<=dy/2) p=(dx==0 || dx==dy/2 || dy==18) ? edge : fill;
            }
            uint32_t packed=((uint32_t)(p[0]>>(8-var.red.length))<<var.red.offset)
                | ((uint32_t)(p[1]>>(8-var.green.length))<<var.green.offset)
                | ((uint32_t)(p[2]>>(8-var.blue.length))<<var.blue.offset);
            memcpy(dest,&packed,bytes);
        }
    }
}
static void draw(void) {
    // Discard window overlays. Unmodified pages share the RAM-backed wallpaper.
    if(madvise(frame,W*H*3,MADV_DONTNEED)!=0) {
        perror("reset desktop");
        result=1;
        return;
    }
    if(view==MENU || view==POWER) surface(319,401,386,286,menu);
    if(view==POWER) {
        rect(329,415,366,257,0xf5f7f2);
        text(352,451,684,"Выключить Север?",0x17333e);
        text(352,500,684,"Файлы этой сессии исчезнут.",0x526b72);
        rect(347,566,151,47,0xdce9dd);
        text(361,577,498,"Да  ·  Enter",0x17333e);
        text(533,577,683,"Отмена  ·  Esc",0x17333e);
    }
    if(view==FILES || view==PREVIEW) file_window();
    time_t now=time(NULL);
    char clockbuf[32];
    strftime(clockbuf,sizeof(clockbuf),"%H:%M UTC",gmtime(&now));
    text(904,726,1024,clockbuf,0x29454f);
    present(0,0,W,H,false);
    present(pointer_x,pointer_y,10,19,true);
}
static void click(void) {
    int x=pointer_x,y=pointer_y;
    if(view==POWER) {
        if(y>=566 && y<=613) {
            if(x>=347 && x<=498) result=11;
            else if(x>=520 && x<=685) view=MENU;
        }
        return;
    }
    if(y>=713 && y<=760) {
        if(x>=424 && x<=472) {view=view==MENU ? DESKTOP : MENU;return;}
        if(x>=488 && x<=536) {open_files();return;}
        if(x>=552 && x<=600) {result=10;return;}
    }
    if(view==MENU) {
        if(x>=335 && x<688 && y>=471 && y<532) open_files();
        else if(x>=335 && x<688 && y>=542 && y<603) result=10;
        else if(x>=342 && x<480 && y>=629 && y<674) view=POWER;
        else view=DESKTOP;
    } else if(view==FILES || view==PREVIEW) {
        if(x>794 && x<851 && y>128 && y<177) view=DESKTOP;
        else if(x>185 && x<290 && y>190 && y<243) back();
        else if(view==FILES && x>=188 && x<834 && y>=258 && y<258+ROWS*35){
            int index=selected/ROWS*ROWS+(y-258)/35;
            if(index<count) {selected=index; open_entry();}
        }
    }
}
static void key(unsigned char c) {
    if(c>='A' && c<='Z') c+='a'-'A';
    if(view==POWER) {if(c=='\r'||c=='\n') result=11; else view=MENU;return;}
    switch(c) {
    case 'm': case ' ': view=view==MENU ? DESKTOP : MENU;break;
    case 'f': open_files();break;
    case 't': result=10;break;
    case 'q': if(view==MENU) view=POWER;break;
    case 27: view=view==PREVIEW ? FILES : DESKTOP;break;
    case 127: case 8: if(view==FILES || view==PREVIEW) back();break;
    case 'j': if(view==FILES && selected+1<count) selected++;break;
    case 'k': if(view==FILES && selected>0) selected--;break;
    case '\r': case '\n': if(view==FILES) open_entry();break;
    }
}
static int clamp(int a,int hi) {return a<0 ? 0 : a>hi ? hi : a;}
int main(void) {
    int fd=open("/dev/fb0",O_RDWR);
    if(fd<0 || ioctl(fd,FBIOGET_FSCREENINFO,&fix) || ioctl(fd,FBIOGET_VSCREENINFO,&var)) return 1;
    unsigned bpp=(var.bits_per_pixel+7)/8;
    if(!var.xres || !var.yres || bpp<2 || bpp>4 ||
       var.red.length>8 || var.green.length>8 || var.blue.length>8 ||
       (uint64_t)(var.yoffset+var.yres-1)*fix.line_length+(var.xoffset+var.xres)*bpp>fix.smem_len) return 1;
    fb=mmap(NULL,fix.smem_len,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if(fb==MAP_FAILED || chdir("/share")) return 1;
    frame=map_asset("desk.rgb",W*H*3,PROT_READ|PROT_WRITE);
    menu=map_asset("menu.rgb",386*286*3,PROT_READ);
    pane=map_asset("files.rgb",692*482*3,PROT_READ);
    atlas=map_asset("font.bin",352*sizeof(*atlas),PROT_READ);
    if(!frame || !menu || !pane || !atlas) return 1;
    struct termios original,raw;
    if(tcgetattr(0,&original)) return 1;
    raw=original; cfmakeraw(&raw); tcsetattr(0,TCSANOW,&raw);
    ioctl(0,KDSETMODE,KD_GRAPHICS);
    struct pollfd input[]={{0,POLLIN,0},{open("/dev/input/mice",O_RDONLY|O_NONBLOCK),POLLIN,0}};
    int previous=0, escape=0;
    bool dirty=true;
    time_t minute=-1;
    while(result<0){
        time_t now=time(NULL);
        time_t current=now/60;
        if(dirty || current!=minute) {draw();minute=current;dirty=false;}
        if(result>=0) break;
        int ready=poll(input,2,escape ? 40 : (int)(60-now%60)*1000);
        if(ready<0 && errno!=EINTR) break;
        if(ready==0 && escape) {escape=0;key(27);dirty=true;}
        if(input[0].revents&POLLIN) {
            unsigned char buf[64]; ssize_t n=read(0,buf,sizeof(buf));
            for(ssize_t i=0;i<n;i++) {
                unsigned char c=buf[i];
                if(escape==1 && c=='[') {escape=2;continue;}
                if(escape==2) {if(c=='A') key('k'); if(c=='B') key('j');escape=0;continue;}
                if(escape==1) {key(27);escape=0;}
                if(c==27) escape=1; else key(c);
            }
            dirty=true;
        }
        if(input[1].revents&POLLIN) {
            uint8_t p[3];
            int old_x=pointer_x,old_y=pointer_y;
            while(read(input[1].fd,p,3)==3) {
                pointer_x=clamp(pointer_x+(signed char)p[1],W-1);
                pointer_y=clamp(pointer_y-(signed char)p[2],H-1);
                if((p[0]&1) && !previous) {click();dirty=true;}
                previous=p[0]&1;
            }
            if(!dirty && (pointer_x!=old_x || pointer_y!=old_y)) {
                present(old_x,old_y,10,19,false);
                present(pointer_x,pointer_y,10,19,true);
            }
        }
    }
    ioctl(0,KDSETMODE,KD_TEXT); tcsetattr(0,TCSAFLUSH,&original);
    return result<0 ? 1 : result;
}
