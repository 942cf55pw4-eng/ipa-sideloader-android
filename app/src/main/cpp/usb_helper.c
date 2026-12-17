#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <sys/stat.h>

#pragma pack(push,1)
typedef struct { uint32_t protocol; uint32_t length; uint32_t magic; uint16_t tx_seq; uint16_t rx_seq; } MuxHeader;
typedef struct { uint32_t major; uint32_t minor; uint32_t padding; } VersionHeader;
typedef struct { uint16_t sport,dport; uint32_t seq,ack; uint8_t off,flags; uint16_t win,sum,urg; } MuxTcp;
#pragma pack(pop)

#define MUX_PROTO_VERSION 0
#define MUX_PROTO_CONTROL 1
#define MUX_PROTO_TCP 6
#define MUX_MAGIC 0xfeedface
#define TH_FIN 0x01
#define TH_SYN 0x02
#define TH_RST 0x04
#define TH_PSH 0x08
#define TH_ACK 0x10

static int g_fd = -1;
static unsigned g_ep_in = 0, g_ep_out = 0;
static uint16_t g_tx_seq = 0, g_rx_seq = 0xffff;
static FILE *g_log = NULL;
#define L(...) do{ if(g_log){ fprintf(g_log,__VA_ARGS__); fprintf(g_log,"\n"); fflush(g_log);} }while(0)

static int bulk_in(void *data, int len, int timeout){
    struct usbdevfs_bulktransfer t; memset(&t,0,sizeof(t));
    t.ep=g_ep_in; t.len=(unsigned)len; t.timeout=(unsigned)timeout; t.data=data;
    int r=ioctl(g_fd, USBDEVFS_BULK, &t); return r>=0?r:-errno;
}
static int bulk_out(const void *data, int len, int timeout){
    struct usbdevfs_bulktransfer t; memset(&t,0,sizeof(t));
    t.ep=g_ep_out; t.len=(unsigned)len; t.timeout=(unsigned)timeout; t.data=(void*)data;
    int r=ioctl(g_fd, USBDEVFS_BULK, &t); return r>=0?r:-errno;
}
static int bulk_out_all(const unsigned char *d, int n){
    int off=0; while(off<n){ int c=n-off; if(c>4096)c=4096; int r=bulk_out(d+off,c,5000); if(r<=0) return r; off+=r; } return off;
}

static int send_mux(uint32_t proto, const void *hdr, uint16_t hdr_len, const void *data, uint32_t data_len){
    uint32_t total = sizeof(MuxHeader)+hdr_len+data_len;
    unsigned char *buf = (unsigned char*)malloc(total); if(!buf) return -1;
    MuxHeader *mh=(MuxHeader*)buf; memset(mh,0,sizeof(*mh));
    mh->protocol=htonl(proto); mh->length=htonl(total); mh->magic=htonl(MUX_MAGIC);
    mh->tx_seq=htons(g_tx_seq++); mh->rx_seq=htons(g_rx_seq);
    if(hdr&&hdr_len) memcpy(buf+sizeof(MuxHeader),hdr,hdr_len);
    if(data&&data_len) memcpy(buf+sizeof(MuxHeader)+hdr_len,data,data_len);
    int r=bulk_out_all(buf,(int)total); free(buf); return r;
}

static int do_handshake(void){
    VersionHeader vh; memset(&vh,0,sizeof(vh)); vh.major=htonl(2); vh.minor=htonl(0);
    int n=send_mux(MUX_PROTO_VERSION,&vh,sizeof(vh),NULL,0);
    L("version sent rc=%d",n); if(n<0) return -1;
    unsigned char buf[4096]; int r=bulk_in(buf,sizeof(buf),5000);
    L("version recv rc=%d",r);
    if(r>=(int)sizeof(MuxHeader)){
        MuxHeader *mh=(MuxHeader*)buf; g_rx_seq=ntohs(mh->tx_seq);
        L("  proto=%u len=%u magic=0x%08x", (unsigned)ntohl(mh->protocol),(unsigned)ntohl(mh->length),(unsigned)ntohl(mh->magic));
        return 0;
    }
    return -1;
}

static void write_all(int fd, const void *buf, int len){
    const unsigned char *p=(const unsigned char*)buf; int off=0;
    while(off<len){ int n=(int)write(fd,p+off,len-off); if(n<=0) return; off+=n; }
}

static int read_full(int fd, void *buf, int len){
    unsigned char *p=(unsigned char*)buf; int off=0;
    while(off<len){ int n=(int)recv(fd,p+off,len-off,0); if(n<=0) return n; off+=n; }
    return off;
}

static void send_plist(int cfd, uint32_t tag, uint32_t msg, const char *xml){
    uint32_t payload = (uint32_t)strlen(xml);
    uint32_t size = 16 + payload;
    unsigned char hdr[16];
    memcpy(hdr+0,&size,4); uint32_t v=1; memcpy(hdr+4,&v,4); memcpy(hdr+8,&msg,4); memcpy(hdr+12,&tag,4);
    write_all(cfd,hdr,16); write_all(cfd,xml,(int)payload);
}

static const char *PLIST_DEVICE_LIST =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
"<plist version=\"1.0\"><dict><key>DeviceList</key><array><dict>"
"<key>DeviceID</key><integer>1</integer><key>MessageType</key><string>Attached</string>"
"<key>Properties</key><dict><key>ConnectionType</key><string>USB</string>"
"<key>DeviceID</key><integer>1</integer><key>ProductID</key><integer>4776</integer>"
"<key>SerialNumber</key><string>000000000001</string></dict></dict></array></dict></plist>";

static const char *PLIST_OK =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
"<plist version=\"1.0\"><dict><key>MessageType</key><string>Result</string><key>Number</key><integer>0</integer></dict></plist>";

static const char *PLIST_EBAD =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
"<plist version=\"1.0\"><dict><key>MessageType</key><string>Result</string><key>Number</key><integer>3</integer></dict></plist>";

static const char *PLIST_PAIRED =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
"<plist version=\"1.0\"><dict><key>PairRecordData</key><data></data></dict></plist>";

static uint16_t parse_port(const char *xml){
    const char *k="<key>PortNumber</key>"; const char *p=strstr(xml,k); if(!p) return 0;
    p=strstr(p,"<integer>"); if(!p) return 0; p+=9; return (uint16_t)strtoul(p,NULL,0);
}
static int has(const char *xml, const char *needle){ return strstr(xml,needle)!=NULL; }

/* very small single-connection TCP-over-mux proxy */
static void handle_connect(int cfd, uint32_t tag, uint16_t port){
    // reply ok on usbmux socket
    send_plist(cfd, tag, 8, PLIST_OK);
    uint16_t sport = (uint16_t)(10000 + (getpid()%1000));
    uint32_t seq = 0, ack = 0, remote_seq = 0;
    // SYN
    MuxTcp th; memset(&th,0,sizeof(th));
    th.sport=htons(sport); th.dport=htons(port); th.seq=htonl(seq); th.ack=htonl(ack); th.off=(5<<4); th.flags=TH_SYN; th.win=htons(65535);
    send_mux(MUX_PROTO_TCP,&th,sizeof(th),NULL,0);
    L("SYN sent sport=%u dport=%u",sport,port);

    // wait for SYN/ACK
    unsigned char buf[65536];
    int got_synack=0;
    for(int i=0;i<20 && !got_synack;i++){
        int r=bulk_in(buf,sizeof(buf),2000);
        if(r < (int)sizeof(MuxHeader)) continue;
        MuxHeader *mh=(MuxHeader*)buf; g_rx_seq=ntohs(mh->tx_seq);
        uint32_t proto=ntohl(mh->protocol); uint32_t len=ntohl(mh->length);
        if(proto!=MUX_PROTO_TCP || len < sizeof(MuxHeader)+sizeof(MuxTcp)) continue;
        MuxTcp *rh=(MuxTcp*)(buf+sizeof(MuxHeader));
        if((rh->flags & (TH_SYN|TH_ACK)) == (TH_SYN|TH_ACK)){
            remote_seq = ntohl(rh->seq);
            ack = remote_seq + 1;
            seq = 1;
            // ACK
            MuxTcp ackp; memset(&ackp,0,sizeof(ackp));
            ackp.sport=htons(sport); ackp.dport=htons(port); ackp.seq=htonl(seq); ackp.ack=htonl(ack); ackp.off=(5<<4); ackp.flags=TH_ACK; ackp.win=htons(65535);
            send_mux(MUX_PROTO_TCP,&ackp,sizeof(ackp),NULL,0);
            got_synack=1;
            L("SYNACK got, ACK sent");
        }
    }
    if(!got_synack){ L("no synack"); return; }

    // proxy loop
    fd_set rfds;
    int maxfd = cfd > g_fd ? cfd : g_fd;
    while(1){
        FD_ZERO(&rfds); FD_SET(cfd,&rfds);
        struct timeval tv; tv.tv_sec=0; tv.tv_usec=200000;
        int sr = select(cfd+1,&rfds,NULL,NULL,&tv);
        if(sr>0 && FD_ISSET(cfd,&rfds)){
            unsigned char data[4096]; int n=(int)recv(cfd,data,sizeof(data),0);
            if(n<=0) break;
            MuxTcp th2; memset(&th2,0,sizeof(th2));
            th2.sport=htons(sport); th2.dport=htons(port); th2.seq=htonl(seq); th2.ack=htonl(ack);
            th2.off=5; th2.flags=TH_ACK|TH_PSH; th2.win=htons(65535);
            send_mux(MUX_PROTO_TCP,&th2,sizeof(th2),data,(uint32_t)n);
            seq += (uint32_t)n;
        }
        // read usb (nonblocking-ish via short timeout)
        int r=bulk_in(buf,sizeof(buf),200);
        if(r < (int)sizeof(MuxHeader)) continue;
        MuxHeader *mh=(MuxHeader*)buf; g_rx_seq=ntohs(mh->tx_seq);
        uint32_t proto=ntohl(mh->protocol); uint32_t len=ntohl(mh->length);
        if(proto!=MUX_PROTO_TCP || len < sizeof(MuxHeader)+sizeof(MuxTcp)) continue;
        MuxTcp *rh=(MuxTcp*)(buf+sizeof(MuxHeader));
        int hdrsz = (rh->off>>4)*4; if(hdrsz < (int)sizeof(MuxTcp)) hdrsz = sizeof(MuxTcp);
        int payload = (int)len - (int)sizeof(MuxHeader) - hdrsz;
        uint32_t rseq = ntohl(rh->seq);
        if(payload > 0 && rseq == ack){
            unsigned char *p = buf + sizeof(MuxHeader) + hdrsz;
            write_all(cfd,p,payload);
            ack += (uint32_t)payload;
            // ACK back
            MuxTcp ackp; memset(&ackp,0,sizeof(ackp));
            ackp.sport=htons(sport); ackp.dport=htons(port); ackp.seq=htonl(seq); ackp.ack=htonl(ack); ackp.off=(5<<4); ackp.flags=TH_ACK; ackp.win=htons(65535);
            send_mux(MUX_PROTO_TCP,&ackp,sizeof(ackp),NULL,0);
        } else if(payload > 0) {
            L("ooo payload=%d rseq=%u ack=%u",payload,rseq,ack);
        }
        if(rh->flags & TH_RST){ L("RST"); break; }
        if(rh->flags & TH_FIN){
            ack = rseq + 1;
            MuxTcp ackp; memset(&ackp,0,sizeof(ackp));
            ackp.sport=htons(sport); ackp.dport=htons(port); ackp.seq=htonl(seq); ackp.ack=htonl(ack); ackp.off=(5<<4); ackp.flags=TH_ACK|TH_FIN; ackp.win=htons(65535);
            send_mux(MUX_PROTO_TCP,&ackp,sizeof(ackp),NULL,0);
            break;
        }
    }
}

static void *client_thread(void *arg){
    int cfd = (int)(intptr_t)arg;
    while(1){
        unsigned char hdr[16]; int n=read_full(cfd,hdr,16); if(n<=0) break;
        uint32_t size=0,version=0,msg=0,tag=0;
        memcpy(&size,hdr+0,4); memcpy(&version,hdr+4,4); memcpy(&msg,hdr+8,4); memcpy(&tag,hdr+12,4);
        if(size < 16 || size > (1<<20)) break;
        uint32_t payload = size-16; char *body=(char*)malloc(payload+1); if(!body) break;
        if(payload>0){ if(read_full(cfd,body,(int)payload)<=0){ free(body); break; } }
        body[payload]=0;
        L("req tag=%u msg=%u body=%.120s", tag,msg,body);
        if(has(body,"ListDevices")){ send_plist(cfd,tag,8,PLIST_DEVICE_LIST); }
        else if(has(body,"ReadBUID")){ send_plist(cfd,tag,8,"<?xml version=\"1.0\" encoding=\"UTF-8\"?><!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\"><plist version=\"1.0\"><dict><key>BUID</key><string>00000000-0000-0000-0000-000000000000</string></dict></plist>"); }
        else if(has(body,"ReadPairRecord")){ send_plist(cfd,tag,8,PLIST_EBAD); }
        else if(has(body,"Listen")){ send_plist(cfd,tag,8,PLIST_OK); /* keep open for events; no events for now */ }
        else if(has(body,"Connect")){
            uint16_t port = parse_port(body); uint16_t real_port = ntohs(port);
            L("Connect port=%u real_port=%u",port, real_port);
            handle_connect(cfd, tag, real_port);
            free(body); break;
        } else {
            send_plist(cfd,tag,8,PLIST_EBAD);
        }
        free(body);
    }
    close(cfd); L("client closed"); return NULL;
}

int main(int argc, char **argv){
    if(argc < 6){
        printf("{\"ok\":false,\"error\":\"usage: usbhelper <devPath> <iface> <epInHex> <epOutHex> <socketPath> [logPath]\"}\n");
        return 1;
    }
    const char *path=argv[1]; int iface=atoi(argv[2]); g_ep_in=(unsigned)strtoul(argv[3],NULL,0); g_ep_out=(unsigned)strtoul(argv[4],NULL,0);
    const char *sock=argv[5]; const char *logp = argc>6?argv[6]:NULL;
    if(logp) g_log=fopen(logp,"a");
    L("start dev=%s iface=%d ep_in=0x%x ep_out=0x%x sock=%s",path,iface,g_ep_in,g_ep_out,sock);

    g_fd = open(path, O_RDWR|O_CLOEXEC);
    if(g_fd < 0){ printf("{\"ok\":false,\"error\":\"open\",\"errno\":%d}\n",errno); return 1; }
    /* Try to ensure a configuration is active (some OTG stacks leave it unset). */
    /* iPhone: usbmux interface lives only in config 3/4 (1=PTP has none), so try those first. */
    static const int cfg_order[] = {3, 4, 1, 2, 5};
    for(int ci=0; ci<5; ci++){
        int cfg = cfg_order[ci];
        int sr = ioctl(g_fd, USBDEVFS_SETCONFIGURATION, &cfg);
        L("setconfig %d rc=%d errno=%d", cfg, sr, sr==0?0:errno);
        if(sr==0) break; /* set; try claim below */
    }
    struct usbdevfs_getdriver gd; memset(&gd,0,sizeof(gd)); gd.interface=iface;
    if(ioctl(g_fd, USBDEVFS_GETDRIVER, &gd)==0){ struct usbdevfs_ioctl cmd; memset(&cmd,0,sizeof(cmd)); cmd.ifno=iface; cmd.ioctl_code=USBDEVFS_DISCONNECT; cmd.data=NULL; ioctl(g_fd, USBDEVFS_IOCTL, &cmd); L("detached %s",gd.driver); }
    unsigned int ifno=(unsigned)iface; int cr=ioctl(g_fd, USBDEVFS_CLAIMINTERFACE,&ifno);
    int first_errno = errno;
    if(cr!=0 && errno!=EBUSY){
        /* Retry after another setconfig attempt */
        int cfg1=3; ioctl(g_fd, USBDEVFS_SETCONFIGURATION, &cfg1);
        cr=ioctl(g_fd, USBDEVFS_CLAIMINTERFACE,&ifno);
    }
    if(cr!=0 && errno!=EBUSY){ printf("{\"ok\":false,\"error\":\"claim\",\"errno\":%d,\"first_errno\":%d}\n",errno,first_errno); return 2; }
    L("claimed");

    if(do_handshake()!=0){ printf("{\"ok\":false,\"error\":\"handshake\"}\n"); return 3; }
    L("handshake ok");

    unlink(sock);
    int srv=socket(AF_UNIX,SOCK_STREAM,0);
    struct sockaddr_un addr; memset(&addr,0,sizeof(addr)); addr.sun_family=AF_UNIX; strncpy(addr.sun_path,sock,sizeof(addr.sun_path)-1);
    if(bind(srv,(struct sockaddr*)&addr,sizeof(addr))!=0){ printf("{\"ok\":false,\"error\":\"bind\",\"errno\":%d}\n",errno); return 4; }
    listen(srv,8);
    chmod(sock,0666);
    printf("{\"ok\":true,\"status\":\"listening\",\"socket\":\"%s\"}\n", sock); fflush(stdout);

    while(1){
        int cfd=accept(srv,NULL,NULL); if(cfd<0) continue;
        L("client accepted");
        pthread_t th; pthread_create(&th,NULL,client_thread,(void*)(intptr_t)cfd); pthread_detach(th);
    }
    return 0;
}




