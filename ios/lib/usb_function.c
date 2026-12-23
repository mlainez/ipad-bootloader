/* SPDX-License-Identifier: GPL-2.0-only */
/* iOS gives a user client to the USB function "PTP" of its device configurations
 * (/System/Library/AppleUSBDevice/USBDeviceConfiguration.plist), whose class, endpoints and
 * traffic are the client's: normally ptpd's, here fastboot's. A configuration reaches the
 * computer only when each of its functions is registered, so iOS appears on USB only after
 * this. The kernel keeps the first registration until iOS restarts; a later client takes over
 * the same endpoints and the computer sees no disconnection. */
#include "usb_function.h"

extern void *IOServiceMatching(const char *);
extern int IOServiceGetMatchingServices(unsigned, void *, unsigned *);
extern unsigned IOIteratorNext(unsigned);
extern int IOObjectRelease(unsigned);
extern const void *IORegistryEntryCreateCFProperty(unsigned, const void *, const void *, unsigned);
extern int IOServiceOpen(unsigned, unsigned, unsigned, unsigned *);
extern int IOServiceClose(unsigned);
extern int IOConnectCallScalarMethod(unsigned, unsigned, const unsigned long long *, unsigned, unsigned long long *,
                                     unsigned *);
extern int IOConnectCallStructMethod(unsigned, unsigned, const void *, size_t, void *, size_t *);
extern unsigned mach_task_self_;
extern const void *CFStringCreateWithCString(const void *, const char *, unsigned);
extern unsigned char CFStringGetCString(const void *, char *, long, unsigned);
extern unsigned long CFGetTypeID(const void *), CFStringGetTypeID(void);
extern void CFRelease(const void *);
extern int strcmp(const char *, const char *);
extern void *memcpy(void *, const void *, size_t);
extern unsigned sleep(unsigned);

#define ASCII 0x08000100u

/* IOUSBDeviceInterfaceUserClient's methods */
enum { OPEN = 0, SET_NAME = 2, SET_CLASS = 3, SET_SUBCLASS = 4, SET_PROTOCOL = 5, CREATE_PIPE = 10, REGISTER = 11,
       READ = 13, WRITE = 14, CREATE_BUFFER = 18 };
enum { BULK = 2, INTERRUPT = 3, OUT = 0, IN = 1, PACKET = 512, BUFFER = 256 << 10 };

static unsigned connection;
static struct {
    unsigned long long pipe, token;
    unsigned char *p;
} in, out;

static int call(unsigned method, const unsigned long long *args, unsigned n, unsigned long long *results, unsigned m)
{
    return IOConnectCallScalarMethod(connection, method, args, n, results, m ? &m : 0);
}

static unsigned find(void)
{
    char name[32];
    unsigned services = 0, service, found = 0;
    const void *key = CFStringCreateWithCString(0, "USBDeviceFunction", ASCII);
    if (key && !IOServiceGetMatchingServices(0, IOServiceMatching("IOUSBDeviceInterface"), &services))
        while (!found && (service = IOIteratorNext(services))) {
            const void *value = IORegistryEntryCreateCFProperty(service, key, 0, 0);
            if (value && CFGetTypeID(value) == CFStringGetTypeID() &&
                CFStringGetCString(value, name, sizeof(name), ASCII) && !strcmp(name, "PTP"))
                found = service;
            else
                IOObjectRelease(service);
            if (value)
                CFRelease(value);
        }
    if (services)
        IOObjectRelease(services);
    if (key)
        CFRelease(key);
    return found;
}

static int create_pipe(unsigned type, unsigned direction, unsigned packet, unsigned interval, unsigned long long *pipe)
{
    unsigned long long args[6] = {type, direction, packet, interval, 0, 0};
    int r = call(CREATE_PIPE, args, 6, pipe, 1);
    return r ? r : *pipe ? 0 : -1;
}

static int create_buffer(unsigned char **p, unsigned long long *token)
{
    unsigned long long size = BUFFER, results[3] = {0, 0, 0};
    int r = call(CREATE_BUFFER, &size, 1, results, 3);
    *p = (unsigned char *)(size_t)results[0];
    *token = results[2];
    return r ? r : *p && results[1] >= BUFFER ? 0 : -1;
}

const char *usb_function_open(int *code)
{
    static const unsigned char identity[3][2] = {{SET_CLASS, 0xff}, {SET_SUBCLASS, 0x42}, {SET_PROTOCOL, 0x03}};
    unsigned long long args[2] = {0, 0}, unused;
    unsigned service = 0;
    *code = 0;
    for (unsigned i = 0; i < 30 && !(service = find()); i++)
        sleep(1);
    if (!service)
        return "finding the interface";
    *code = IOServiceOpen(service, mach_task_self_, 0, &connection);
    IOObjectRelease(service);
    if (*code)
        return "opening the interface";
    if ((*code = call(OPEN, args, 1, 0, 0)))
        return "taking the interface";
    for (unsigned i = 0; i < 3; i++) {
        args[0] = identity[i][1];
        if ((*code = call(identity[i][0], args, 2, 0, 0)))
            return "setting the interface's class";
    }
    IOConnectCallStructMethod(connection, SET_NAME, "fastboot", sizeof("fastboot"), 0, 0);
    /* The interrupt endpoint carries nothing. With two endpoints, usbmuxd takes the interface
     * for its own (it accepts any vendor-specific one of two), and the SSH over the cable and
     * fastboot both stop working. */
    if ((*code = create_pipe(BULK, IN, PACKET, 0, &in.pipe)) || (*code = create_pipe(BULK, OUT, PACKET, 0, &out.pipe)) ||
        (*code = create_pipe(INTERRUPT, IN, 64, 10, &unused)))
        return "creating the endpoints";
    if ((*code = create_buffer(&in.p, &in.token)) || (*code = create_buffer(&out.p, &out.token)))
        return "creating the buffers";
    if ((*code = call(REGISTER, 0, 0, 0, 0)))
        return "registering the interface";
    return 0;
}

long usb_function_read(void *p, size_t size)
{
    /* whole packets: a longer one than was asked for would be an error */
    size_t ask = (size + PACKET - 1) & ~(size_t)(PACKET - 1), n;
    unsigned long long args[3] = {out.pipe, out.token, ask < BUFFER ? ask : BUFFER}, got = 0;
    if (call(READ, args, 3, &got, 1) || got > BUFFER)
        return -1;
    n = (size_t)got < size ? (size_t)got : size;
    memcpy(p, out.p, n);
    return (long)n;
}

int usb_function_write(const void *p, size_t size)
{
    while (size) {
        size_t n = size < BUFFER ? size : BUFFER;
        unsigned long long args[3] = {in.pipe, in.token, n}, sent = 0;
        memcpy(in.p, p, n);
        if (call(WRITE, args, 3, &sent, 1) || sent != n)
            return -1;
        p = (const char *)p + n;
        size -= n;
    }
    return 0;
}
