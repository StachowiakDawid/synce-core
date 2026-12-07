/*
 * usbserial-bridge: talk to a Windows CE device in "USB serial" ActiveSync
 * mode (Microsoft 045e:00ce and the vendor IDs the Linux "ipaq" driver
 * knows) from macOS user space, with libusb.
 *
 *   usbserial-bridge probe     show endpoints, raise DTR, dump what arrives
 *   usbserial-bridge pty       answer CLIENT with CLIENTSERVER, then copy
 *                              stdin -> bulk OUT and bulk IN -> stdout.
 *                              Meant for pppd's "pty" option.
 *
 * Options: -v VID -p PID (hex) to pick a device; default 045e:00ce.
 *          -d N  hex-dump the first N bytes in each direction to stderr.
 *
 * The device side is the same as with the Linux ipaq driver: a vendor
 * interface with one bulk IN and one bulk OUT endpoint, DTR raised with
 * the CDC SET_CONTROL_LINE_STATE request, then the device sends "CLIENT",
 * expects "CLIENTSERVER" and starts PPP.
 */
#include <errno.h>
#include <stdarg.h>
#include <libusb.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static libusb_device_handle *h;
static unsigned char ep_in, ep_out;
static int iface = -1;
static volatile int stop;
static int debug_bytes; /* -d N: hex-dump the first N bytes each way */
static int dumped_in, dumped_out;

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("usbserial-bridge: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static int open_dev(uint16_t vid, uint16_t pid)
{
    int r = libusb_init(NULL);
    if (r) { logf_("libusb_init: %s", libusb_strerror(r)); return -1; }
    h = libusb_open_device_with_vid_pid(NULL, vid, pid);
    if (!h) { logf_("device %04x:%04x not found (or no access)", vid, pid); return -1; }

    libusb_device *d = libusb_get_device(h);
    struct libusb_config_descriptor *cfg;
    if ((r = libusb_get_active_config_descriptor(d, &cfg))) {
        logf_("config descriptor: %s", libusb_strerror(r)); return -1;
    }
    for (int i = 0; i < cfg->bNumInterfaces && iface < 0; i++) {
        const struct libusb_interface_descriptor *id = &cfg->interface[i].altsetting[0];
        unsigned char in = 0, out = 0;
        for (int e = 0; e < id->bNumEndpoints; e++) {
            const struct libusb_endpoint_descriptor *ed = &id->endpoint[e];
            if ((ed->bmAttributes & 3) != LIBUSB_TRANSFER_TYPE_BULK) continue;
            if (ed->bEndpointAddress & 0x80) { if (!in) in = ed->bEndpointAddress; }
            else if (!out) out = ed->bEndpointAddress;
        }
        if (in && out) { iface = id->bInterfaceNumber; ep_in = in; ep_out = out; }
    }
    libusb_free_config_descriptor(cfg);
    if (iface < 0) { logf_("no interface with bulk IN+OUT"); return -1; }

    libusb_set_auto_detach_kernel_driver(h, 1);
    if ((r = libusb_claim_interface(h, iface))) {
        logf_("claim interface %d: %s", iface, libusb_strerror(r)); return -1;
    }
    logf_("interface %d, bulk in 0x%02x, out 0x%02x", iface, ep_in, ep_out);

    /* Raise DTR|RTS. Like the Linux ipaq driver, retry: the device often
     * NAKs this until its USB function has finished starting. */
    for (int t = 0; t < 100; t++) {
        r = libusb_control_transfer(h, 0x21, 0x22, 0x3, iface, NULL, 0, 1000);
        if (r >= 0) break;
        usleep(100000);
    }
    if (r < 0) logf_("SET_CONTROL_LINE_STATE failed: %s (continuing)", libusb_strerror(r));
    return 0;
}

static int bulk_read(unsigned char *buf, int len, int timeout_ms)
{
    int got = 0;
    int r = libusb_bulk_transfer(h, ep_in, buf, len, &got, timeout_ms);
    if (r == LIBUSB_ERROR_TIMEOUT) return got;
    if (r) { logf_("bulk read: %s", libusb_strerror(r)); return -1; }
    return got;
}

static int bulk_write(const unsigned char *buf, int len)
{
    while (len > 0) {
        int sent = 0;
        int r = libusb_bulk_transfer(h, ep_out, (unsigned char *)buf, len, &sent, 5000);
        if (r && r != LIBUSB_ERROR_TIMEOUT) { logf_("bulk write: %s", libusb_strerror(r)); return -1; }
        buf += sent; len -= sent;
    }
    return 0;
}

static void dump(const unsigned char *b, int n)
{
    for (int i = 0; i < n; i += 16) {
        fprintf(stderr, "  %04x ", i);
        for (int j = 0; j < 16; j++)
            j < n - i ? fprintf(stderr, " %02x", b[i + j]) : fputs("   ", stderr);
        fputs("  ", stderr);
        for (int j = 0; j < 16 && j < n - i; j++)
            fputc(b[i + j] >= 32 && b[i + j] < 127 ? b[i + j] : '.', stderr);
        fputc('\n', stderr);
    }
}

/* Wait for "CLIENT" from the device and answer "CLIENTSERVER".
 * seconds <= 0: wait for as long as it takes. */
static int handshake(int seconds)
{
    unsigned char buf[4096];
    char seen[64] = "";
    for (int t = 0; seconds <= 0 || t < seconds * 2; t++) {
        if (stop) return -1;
        if (t == 20) logf_("waiting for the device to start ActiveSync (CLIENT)...");
        int n = bulk_read(buf, sizeof buf, 500);
        if (n < 0) return -1;
        if (n == 0) continue;
        size_t sl = strlen(seen);
        for (int i = 0; i < n; i++) {
            if (sl == sizeof seen - 1) { memmove(seen, seen + 1, sl); sl--; }
            seen[sl++] = buf[i] ? buf[i] : '.';
            seen[sl] = 0;
        }
        if (strstr(seen, "CLIENT")) {
            logf_("got CLIENT, answering CLIENTSERVER");
            return bulk_write((const unsigned char *)"CLIENTSERVER", 12);
        }
        logf_("before handshake, %d bytes:", n);
        dump(buf, n);
        /* PPP frames (0x7e flags) instead of CLIENT: the device kept its PPP
         * session from an earlier connection. Skip the handshake and let
         * pppd renegotiate LCP with it. */
        if (n >= 2 && buf[0] == 0x7e && buf[n - 1] == 0x7e) {
            logf_("device is already speaking PPP; skipping CLIENT handshake");
            return 0;
        }
    }
    logf_("no CLIENT from the device within %d s", seconds);
    return -1;
}

static void *usb_to_stdout(void *arg)
{
    (void)arg;
    unsigned char buf[16384];
    int errors = 0;
    while (!stop) {
        /* No timeout: on macOS a timed-out bulk IN transfer is aborted,
         * which can desynchronise the pipe and end in I/O errors. */
        int got = 0;
        int r = libusb_bulk_transfer(h, ep_in, buf, sizeof buf, &got, 0);
        int n = got;
        if (r == LIBUSB_ERROR_NO_DEVICE) { logf_("device gone"); stop = 1; break; }
        if (r) {
            logf_("bulk read: %s (%d bytes); clearing halt and retrying", libusb_strerror(r), got);
            if (++errors > 20) { logf_("too many read errors"); stop = 1; break; }
            libusb_clear_halt(h, ep_in);
            usleep(50000);
            if (n <= 0) continue;
        } else errors = 0;
        if (n > 0 && dumped_in < debug_bytes) {
            logf_("device -> host, %d bytes:", n); dump(buf, n); dumped_in += n;
        }
        for (int off = 0; off < n;) {
            ssize_t w = write(1, buf + off, n - off);
            if (w < 0) { if (errno == EINTR) continue; stop = 1; break; }
            off += w;
        }
    }
    return NULL;
}

static int cmd_pty(void)
{
    if (handshake(0)) return 1;
    pthread_t th;
    pthread_create(&th, NULL, usb_to_stdout, NULL);
    unsigned char buf[16384];
    while (!stop) {
        ssize_t n = read(0, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { logf_("stdin closed"); break; }
        if (dumped_out < debug_bytes) {
            logf_("host -> device, %zd bytes:", n); dump(buf, (int)n); dumped_out += n;
        }
        if (bulk_write(buf, (int)n)) break;
    }
    /* The reader thread blocks in a read without timeout; don't join it,
     * just leave (the OS releases the interface). */
    stop = 1;
    _exit(0);
}

static int cmd_probe(void)
{
    unsigned char buf[4096];
    logf_("reading for 10 s (unlock/connect the device if nothing comes)");
    int total = 0;
    for (int t = 0; t < 20; t++) {
        int n = bulk_read(buf, sizeof buf, 500);
        if (n < 0) return 1;
        if (n > 0) { dump(buf, n); total += n; }
        if (n > 0 && memmem(buf, n, "CLIENT", 6)) {
            logf_("device said CLIENT: handshake works; not answering in probe mode");
            break;
        }
    }
    logf_("%d bytes received", total);
    return 0;
}

static void on_sig(int s) { (void)s; stop = 1; }

int main(int argc, char **argv)
{
    unsigned vid = 0x045e, pid = 0x00ce;
    int c;
    while ((c = getopt(argc, argv, "v:p:d:")) != -1) {
        if (c == 'd') debug_bytes = atoi(optarg);
        else if (c == 'v') vid = strtoul(optarg, NULL, 16);
        else if (c == 'p') pid = strtoul(optarg, NULL, 16);
        else return 2;
    }
    if (optind >= argc) {
        fprintf(stderr, "usage: %s [-v vid] [-p pid] probe|pty\n", argv[0]);
        return 2;
    }
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGHUP, on_sig);
    if (open_dev(vid, pid)) return 1;
    int rc = !strcmp(argv[optind], "probe") ? cmd_probe()
           : !strcmp(argv[optind], "pty") ? cmd_pty() : 2;
    libusb_release_interface(h, iface);
    libusb_close(h);
    libusb_exit(NULL);
    return rc;
}
