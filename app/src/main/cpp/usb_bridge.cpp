// Direct USB access through the fd handed over by Android UsbManager.
// No root, no usbmuxd daemon, no shell — just usbdevfs ioctls on the fd that
// the app obtained after the standard USB permission dialog.

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {

int g_fd = -1;
int g_ep_in = 0;
int g_ep_out = 0;
int g_packet_size = 64;

char *dup_json(const std::string &s) {
    char *buf = static_cast<char *>(malloc(s.size() + 1));
    if (buf == nullptr) {
        return nullptr;
    }
    std::memcpy(buf, s.c_str(), s.size() + 1);
    return buf;
}

}  // namespace

extern "C" {

/** Frees a string returned by usb_bridge_connect. */
void usb_bridge_string_free(char *ptr) {
    free(ptr);
}

/**
 * Initialise the USB bridge from a UsbDeviceConnection fd + bulk endpoints.
 * Interface is claimed by UsbManager already; if not, try usbdevfs as well.
 */
char *usb_bridge_connect(int fd, int iface, int ep_in, int ep_out,
                         int packet_size, int vid, int pid) {
    g_fd = -1;
    if (fd < 0) {
        return dup_json("{\"ok\":false,\"error\":\"bad fd\"}");
    }
    g_fd = fd;
    g_ep_in = ep_in;
    g_ep_out = ep_out;
    g_packet_size = packet_size > 0 ? packet_size : 64;

    // Already claimed by UsbManager.claimInterface(); tolerate EINVAL/EBUSY.
    unsigned int interface_id = static_cast<unsigned int>(iface);
    int rc = ioctl(fd, USBDEVFS_CLAIMINTERFACE, &interface_id);
    bool claimed = (rc == 0 || errno == EBUSY || errno == EINVAL);

    char buf[512];
    std::snprintf(
        buf, sizeof(buf),
        "{\"ok\":%s,\"vid\":\"0x%04X\",\"pid\":\"0x%04X\",\"fd\":%d,"
        "\"interface\":%d,\"ep_in\":\"0x%02X\",\"ep_out\":\"0x%02X\","
        "\"packet_size\":%d,\"claimed\":%s,\"transport\":\"usbdevfs bulk\"}",
        claimed ? "true" : "false", vid, pid, fd, iface, ep_in, ep_out,
        g_packet_size, claimed ? "true" : "false");
    return dup_json(buf);
}

/** Low-level bulk IN. Returns bytes read, or negative errno. */
int usb_bridge_bulk_read(unsigned char *data, int len, int timeout_ms) {
    if (g_fd < 0 || data == nullptr || len <= 0) return -EINVAL;
    usbdevfs_bulktransfer transfer = {};
    transfer.ep = static_cast<unsigned int>(g_ep_in);
    transfer.len = static_cast<unsigned int>(len);
    transfer.data = data;
    transfer.timeout = static_cast<unsigned int>(timeout_ms);
    int rc = ioctl(g_fd, USBDEVFS_BULK, &transfer);
    return rc >= 0 ? rc : -errno;
}

/** Low-level bulk OUT. Returns bytes written, or negative errno. */
int usb_bridge_bulk_write(const unsigned char *data, int len, int timeout_ms) {
    if (g_fd < 0 || data == nullptr || len <= 0) return -EINVAL;
    usbdevfs_bulktransfer transfer = {};
    transfer.ep = static_cast<unsigned int>(g_ep_out);
    transfer.len = static_cast<unsigned int>(len);
    transfer.data = const_cast<unsigned char *>(data);
    transfer.timeout = static_cast<unsigned int>(timeout_ms);
    int rc = ioctl(g_fd, USBDEVFS_BULK, &transfer);
    return rc >= 0 ? rc : -errno;
}

void usb_bridge_close() {
    if (g_fd >= 0) {
        close(g_fd);
        g_fd = -1;
    }
}

}  // extern "C"
