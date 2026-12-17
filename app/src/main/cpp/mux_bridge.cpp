#include <arpa/inet.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <android/log.h>
#define LOG_TAG "MuxBridge"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
extern "C" int usb_bridge_bulk_read(unsigned char *data, int len, int timeout_ms);
extern "C" int usb_bridge_bulk_write(const unsigned char *data, int len, int timeout_ms);
namespace {
#pragma pack(push,1)
struct MuxHeader { uint32_t protocol,length,magic; uint16_t tx_seq,rx_seq; };
struct VersionHeader { uint32_t major,minor,padding; };
struct MuxTcp { uint16_t sport,dport; uint32_t seq,ack; uint8_t off,flags; uint16_t win,sum,urg; };
#pragma pack(pop)
constexpr uint32_t MUX_PROTO_VERSION=0, MUX_PROTO_TCP=6, MUX_MAGIC=0xfeedface;
constexpr uint8_t TH_FIN=1,TH_SYN=2,TH_RST=4,TH_PSH=8,TH_ACK=16;
static uint16_t g_tx_seq=0, g_rx_seq=0xffff;
static bool g_handshake_done=false; static std::string g_handshake_detail="not started";
static pthread_mutex_t g_usb_mu = PTHREAD_MUTEX_INITIALIZER;

static int bulk_in(void* d,int len,int to){ return usb_bridge_bulk_read((unsigned char*)d,len,to); }
static int bulk_out_all(const unsigned char* d,int n){ int off=0; while(off<n){ int c=n-off; if(c>4096)c=4096; int r=usb_bridge_bulk_write(d+off,c,5000); if(r<=0) return r; off+=r;} return off; }
static uint16_t tcp_checksum(const void* data, int len){
    uint32_t sum = 0; const uint16_t* p = (const uint16_t*)data;
    while(len > 1){ sum += *p++; len -= 2; }
    if(len == 1){ sum += *(const uint8_t*)p; }
    while(sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}
static int send_mux(uint32_t proto,const void* hdr,uint16_t hdr_len,const void* data,uint32_t data_len){
    uint32_t total=sizeof(MuxHeader)+hdr_len+data_len; std::string buf(total,'\0');
    auto* mh=(MuxHeader*)buf.data(); mh->protocol=htonl(proto); mh->length=htonl(total); mh->magic=htonl(MUX_MAGIC);
    mh->tx_seq=htons(g_tx_seq++); mh->rx_seq=htons(g_rx_seq);
    if(hdr&&hdr_len) memcpy(buf.data()+sizeof(MuxHeader),hdr,hdr_len);
    if(data&&data_len) memcpy(buf.data()+sizeof(MuxHeader)+hdr_len,data,data_len);
    // Compute TCP checksum (no IP pseudo-header for usbmux)
    if(proto == MUX_PROTO_TCP && hdr_len >= sizeof(MuxTcp)){
        auto* th = (MuxTcp*)(buf.data()+sizeof(MuxHeader));
        th->sum = 0;
        // checksum over tcp header + payload
        int tcp_len = (int)hdr_len + (int)data_len;
        th->sum = tcp_checksum(th, tcp_len);
        if(th->sum == 0) th->sum = 0xffff;
    }
    return bulk_out_all((const unsigned char*)buf.data(),(int)total);
}
static bool usb_handshake_locked(){
    if(g_handshake_done){ g_handshake_detail="already done"; return true; }
    VersionHeader vh{}; vh.major=htonl(2); vh.minor=htonl(0);
    int n=send_mux(MUX_PROTO_VERSION,&vh,sizeof(vh),nullptr,0); LOGI("version sent rc=%d",n);
    if(n<0){ g_handshake_detail="send failed rc="+std::to_string(n); return false; }
    unsigned char buf[4096]; int r=bulk_in(buf,sizeof(buf),5000); LOGI("version recv rc=%d",r);
    if(r>=(int)sizeof(MuxHeader)){
        auto* mh=(MuxHeader*)buf; g_rx_seq=ntohs(mh->tx_seq);
        char tmp[256]; snprintf(tmp,sizeof(tmp),"ok bytes=%d proto=%u len=%u magic=0x%08x tx=%u rx=%u",r,(unsigned)ntohl(mh->protocol),(unsigned)ntohl(mh->length),(unsigned)ntohl(mh->magic),(unsigned)ntohs(mh->tx_seq),(unsigned)ntohs(mh->rx_seq));
        // Reset mux seq counters for TCP phase
        g_tx_seq = 0;
        g_rx_seq = 0;
        g_handshake_detail=tmp; LOGI("%s",tmp); g_handshake_done=true; return true;
    }
    g_handshake_detail = r==0?"no response (timeout/0 bytes)":"short/error read rc="+std::to_string(r);
    return false;
}
static void write_all_fd(int fd,const void*buf,int len){ const unsigned char*p=(const unsigned char*)buf; int off=0; while(off<len){ int n=(int)write(fd,p+off,len-off); if(n<=0) return; off+=n; } }
static int read_full(int fd,void*buf,int len){ unsigned char*p=(unsigned char*)buf; int off=0; while(off<len){ int n=(int)recv(fd,p+off,len-off,0); if(n<=0) return n; off+=n;} return off; }
static void send_plist(int cfd,uint32_t tag,uint32_t msg,const std::string& xml){ uint32_t size=16+(uint32_t)xml.size(); uint32_t v=1; unsigned char hdr[16]; memcpy(hdr,&size,4); memcpy(hdr+4,&v,4); memcpy(hdr+8,&msg,4); memcpy(hdr+12,&tag,4); write_all_fd(cfd,hdr,16); write_all_fd(cfd,xml.data(),(int)xml.size()); }
static const char* PLIST_DEVICE_LIST =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
"<plist version=\"1.0\"><dict><key>DeviceList</key><array><dict><key>DeviceID</key><integer>1</integer><key>MessageType</key><string>Attached</string>"
"<key>Properties</key><dict><key>ConnectionType</key><string>USB</string><key>DeviceID</key><integer>1</integer><key>ProductID</key><integer>4776</integer>"
"<key>SerialNumber</key><string>000000000001</string></dict></dict></array></dict></plist>";
static const char* PLIST_OK =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
"<plist version=\"1.0\"><dict><key>MessageType</key><string>Result</string><key>Number</key><integer>0</integer></dict></plist>";
static const char* PLIST_EBAD =
"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
"<plist version=\"1.0\"><dict><key>MessageType</key><string>Result</string><key>Number</key><integer>3</integer></dict></plist>";
static uint16_t parse_port(const std::string& xml){ auto p=xml.find("<key>PortNumber</key>"); if(p==std::string::npos) return 0; p=xml.find("<integer>",p); if(p==std::string::npos) return 0; p+=9; auto e=xml.find("</integer>",p); if(e==std::string::npos) return 0; return (uint16_t)strtoul(xml.substr(p,e-p).c_str(),nullptr,0); }
static bool has(const std::string& s,const char*n){ return s.find(n)!=std::string::npos; }

static void handle_connect(int cfd,uint32_t tag,uint16_t port){
    send_plist(cfd,tag,8,PLIST_OK);
    uint16_t sport = (uint16_t)(20000 + (getpid()%10000));
    uint32_t seq=0, ack=0;
    MuxTcp syn{}; syn.sport=htons(sport); syn.dport=htons(port); syn.seq=htonl(seq); syn.ack=htonl(ack); syn.off=5; syn.flags=TH_SYN; syn.win=htons(65535);
    pthread_mutex_lock(&g_usb_mu); send_mux(MUX_PROTO_TCP,&syn,sizeof(syn),nullptr,0); pthread_mutex_unlock(&g_usb_mu);
    LOGI("SYN sent sport=%u dport=%u",sport,port);

    unsigned char buf[65536]; bool got_synack=false;
    for(int i=0;i<30 && !got_synack;i++){
        pthread_mutex_lock(&g_usb_mu);
        int r=bulk_in(buf,sizeof(buf),1000);
        pthread_mutex_unlock(&g_usb_mu);
        if(r < (int)sizeof(MuxHeader)) { LOGI("wait rx r=%d", r); continue; }
        auto* mh=(MuxHeader*)buf; g_rx_seq=ntohs(mh->tx_seq);
        uint32_t proto=ntohl(mh->protocol), len=ntohl(mh->length);
        LOGI("wait rx r=%d proto=%u len=%u tx=%u", r, proto, len, (unsigned)ntohs(mh->tx_seq));
        if(proto!=MUX_PROTO_TCP || len < sizeof(MuxHeader)+sizeof(MuxTcp)) {
            int dump = r; if(dump>96) dump=96;
            char hex[256]; int pos=0; for(int k=0;k<dump && pos < (int)sizeof(hex)-4;k++){ pos+=snprintf(hex+pos,sizeof(hex)-pos,"%02x",buf[k]); }
            hex[pos]=0; LOGI("non-tcp payload hex=%s", hex);
            continue;
        }
        auto* rh=(MuxTcp*)(buf+sizeof(MuxHeader));
        LOGI("tcp flags=0x%02x sport=%u dport=%u seq=%u ack=%u", rh->flags, ntohs(rh->sport), ntohs(rh->dport), ntohl(rh->seq), ntohl(rh->ack));
        if((rh->flags & (TH_SYN|TH_ACK))==(TH_SYN|TH_ACK)){
            uint32_t remote_seq=ntohl(rh->seq); ack=remote_seq+1; seq=1;
            MuxTcp ackp{}; ackp.sport=htons(sport); ackp.dport=htons(port); ackp.seq=htonl(seq); ackp.ack=htonl(ack); ackp.off=(5<<4); ackp.flags=TH_ACK; ackp.win=htons(65535);
            pthread_mutex_lock(&g_usb_mu); send_mux(MUX_PROTO_TCP,&ackp,sizeof(ackp),nullptr,0); pthread_mutex_unlock(&g_usb_mu);
            got_synack=true; LOGI("SYNACK ok");
        } else if(rh->flags & TH_RST){
            LOGE("got RST from device");
            return;
        }
    }
    if(!got_synack){ LOGE("no synack for port %u",port); return; }

    while(true){
        fd_set rfds; FD_ZERO(&rfds); FD_SET(cfd,&rfds);
        struct timeval tv{0,200000};
        int sr=select(cfd+1,&rfds,NULL,NULL,&tv);
        if(sr>0 && FD_ISSET(cfd,&rfds)){
            unsigned char data[4096]; int n=(int)recv(cfd,data,sizeof(data),0); if(n<=0) break;
            MuxTcp th{}; th.sport=htons(sport); th.dport=htons(port); th.seq=htonl(seq); th.ack=htonl(ack); th.off=(5<<4); th.flags=TH_ACK|TH_PSH; th.win=htons(65535);
            pthread_mutex_lock(&g_usb_mu); send_mux(MUX_PROTO_TCP,&th,sizeof(th),data,(uint32_t)n); pthread_mutex_unlock(&g_usb_mu);
            seq += (uint32_t)n;
        }
        pthread_mutex_lock(&g_usb_mu);
        int r=bulk_in(buf,sizeof(buf),200);
        pthread_mutex_unlock(&g_usb_mu);
        if(r < (int)sizeof(MuxHeader)) continue;
        auto* mh=(MuxHeader*)buf; g_rx_seq=ntohs(mh->tx_seq);
        uint32_t proto=ntohl(mh->protocol), len=ntohl(mh->length);
        if(proto!=MUX_PROTO_TCP || len < sizeof(MuxHeader)+sizeof(MuxTcp)) continue;
        auto* rh=(MuxTcp*)(buf+sizeof(MuxHeader));
        int hdrsz=(rh->off>>4)*4; if(hdrsz < (int)sizeof(MuxTcp)) hdrsz=sizeof(MuxTcp);
        int payload=(int)len - (int)sizeof(MuxHeader) - hdrsz;
        uint32_t rseq=ntohl(rh->seq);
        if(payload>0 && rseq==ack){
            unsigned char* p=buf+sizeof(MuxHeader)+hdrsz; write_all_fd(cfd,p,payload); ack += (uint32_t)payload;
            MuxTcp ackp{}; ackp.sport=htons(sport); ackp.dport=htons(port); ackp.seq=htonl(seq); ackp.ack=htonl(ack); ackp.off=(5<<4); ackp.flags=TH_ACK; ackp.win=htons(65535);
            pthread_mutex_lock(&g_usb_mu); send_mux(MUX_PROTO_TCP,&ackp,sizeof(ackp),nullptr,0); pthread_mutex_unlock(&g_usb_mu);
        }
        if(rh->flags & TH_RST){ LOGI("RST"); break; }
        if(rh->flags & TH_FIN){
            ack = rseq + 1;
            MuxTcp ackp{}; ackp.sport=htons(sport); ackp.dport=htons(port); ackp.seq=htonl(seq); ackp.ack=htonl(ack); ackp.off=(5<<4); ackp.flags=TH_ACK|TH_FIN; ackp.win=htons(65535);
            pthread_mutex_lock(&g_usb_mu); send_mux(MUX_PROTO_TCP,&ackp,sizeof(ackp),nullptr,0); pthread_mutex_unlock(&g_usb_mu);
            break;
        }
    }
}

static void* client_thread(void* arg){
    int cfd=(int)(intptr_t)arg;
    while(true){
        unsigned char hdr[16]; int n=read_full(cfd,hdr,16); if(n<=0) break;
        uint32_t size=0,version=0,msg=0,tag=0; memcpy(&size,hdr,4); memcpy(&version,hdr+4,4); memcpy(&msg,hdr+8,4); memcpy(&tag,hdr+12,4);
        if(size<16 || size>(1<<20)) break;
        std::string body(size-16,'\0'); if(size>16 && read_full(cfd,body.data(),(int)body.size())<=0) break;
        LOGI("req tag=%u msg=%u %.80s",tag,msg,body.c_str());
        if(has(body,"ListDevices")) send_plist(cfd,tag,8,PLIST_DEVICE_LIST);
        else if(has(body,"ReadBUID")) send_plist(cfd,tag,8,"<?xml version=\"1.0\" encoding=\"UTF-8\"?><!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\"><plist version=\"1.0\"><dict><key>BUID</key><string>00000000-0000-0000-0000-000000000000</string></dict></plist>");
        else if(has(body,"ReadPairRecord")) send_plist(cfd,tag,8,PLIST_EBAD);
        else if(has(body,"Listen")) { send_plist(cfd,tag,8,PLIST_OK); /* keep open */ }
        else if(has(body,"Connect")) { uint16_t port=parse_port(body); LOGI("Connect port=%u",port); uint16_t real_port = ntohs(port); LOGI("Connect port=%u real_port=%u",port,real_port); handle_connect(cfd,tag,real_port); break; }
        else send_plist(cfd,tag,8,PLIST_EBAD);
    }
    close(cfd); LOGI("client closed"); return nullptr;
}
} // namespace

extern "C" int mux_bridge_start(const char* socket_path){
    unlink(socket_path);
    int srv=socket(AF_UNIX,SOCK_STREAM,0); if(srv<0){ LOGE("socket: %s",strerror(errno)); return -1; }
    sockaddr_un addr{}; addr.sun_family=AF_UNIX; strncpy(addr.sun_path,socket_path,sizeof(addr.sun_path)-1);
    if(bind(srv,(sockaddr*)&addr,sizeof(addr))<0){ LOGE("bind: %s",strerror(errno)); close(srv); return -1; }
    listen(srv,8); chmod(socket_path,0666); LOGI("listening on %s",socket_path);
    pthread_t th; pthread_create(&th,nullptr,[](void* a)->void*{ int s=(int)(intptr_t)a; while(true){ int c=accept(s,nullptr,nullptr); if(c<0) break; LOGI("client accepted"); pthread_t t; pthread_create(&t,nullptr,client_thread,(void*)(intptr_t)c); pthread_detach(t);} return nullptr; }, (void*)(intptr_t)srv); pthread_detach(th);
    return 0;
}
extern "C" const char* mux_bridge_handshake(){
    pthread_mutex_lock(&g_usb_mu);
    bool ok = usb_handshake_locked();
    pthread_mutex_unlock(&g_usb_mu);
    (void)ok;
    return g_handshake_detail.c_str();
}





