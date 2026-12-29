#include "Touchpad.h"
#include <Protocol/DriverBinding.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleTextIn.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/DevicePathLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/I2cIo.h>
#include <Protocol/I2cEnumerate.h>
#include <Protocol/SimplePointer.h>

#define PAD_BYTES 256
typedef struct {
    UINT32 bit, width, max;
} Field;
typedef struct {
    Field tip, x, y, confidence, id;
} Finger;
typedef struct {
    Field count, button, scan, mode, surface, buttonSwitch;
    unsigned modeId, modeBytes, switchId, switchBytes;
    Finger finger[10];
    unsigned fingers, id, bytes;
} Report;
typedef struct {
    UINT32 page, size, count, max, id;
} Globals;
typedef struct {
    unsigned contacts;
    UINT32 x, y;
    BOOLEAN button;
} Frame;

static UINT32 bits(const UINT8 *p, Field f)
{
    UINT32 v = 0;
    for (unsigned i = 0; i < f.width; ++i)
        v |= (UINT32)((p[(f.bit + i) / 8] >> ((f.bit + i) % 8)) & 1) << i;
    return v;
}

// Parse short HID items. Keep independent input offsets per report ID;
// Feature/Output fields never advance the Input cursor.
static BOOLEAN parse(const UINT8 *p, UINTN n, Report *r)
{
    Globals g = {0}, stack[8];
    unsigned sp = 0, depth = 0, pad = 0, finger = 0, used = 0, lo = 0, hi = 0;
    UINT32 usage[32], offsets[256] = {0}, features[256] = {0};
    BOOLEAN config = FALSE;
    BOOLEAN selected = FALSE;
    ZeroMem(r, sizeof(*r));
    while (n) {
        UINT8 tag = *p++;
        --n;
        unsigned size = tag & 3;
        if (size == 3) size = 4;
        if (size > n || tag == 0xfe) return FALSE;
        UINT32 v = 0;
        for (unsigned i = 0; i < size; ++i) v |= (UINT32)*p++ << (8 * i);
        n -= size;
        switch (tag & 0xfc) {
        case 0x04: g.page = v; break;
        case 0x24: g.max = v; break;
        case 0x74: g.size = v; break;
        case 0x84: if (!v || v > 255) return FALSE; g.id = v; break;
        case 0x94: g.count = v; break;
        case 0xa4: if (sp >= ARRAY_SIZE(stack)) return FALSE; stack[sp++] = g; break;
        case 0xb4: if (!sp) return FALSE; g = stack[--sp]; break;
        case 0x08:
            if (used >= ARRAY_SIZE(usage)) return FALSE;
            usage[used++] = size == 4 ? v : (g.page << 16) | v;
            break;
        case 0x18: lo = (g.page << 16) | v; break;
        case 0x28: hi = (g.page << 16) | v; break;
        case 0xa0:
            ++depth;
            if (depth == 1) config = used && usage[0] == 0xd000e && v == 1;
            if (depth == 1 && used && usage[0] == 0xd0005 && v == 1) pad = depth;
            if (pad && used && usage[0] == 0xd0022) {
                if (finger || r->fingers >= ARRAY_SIZE(r->finger)) return FALSE;
                finger = depth;
                ++r->fingers;
            }
            break;
        case 0xc0:
            if (!depth) return FALSE;
            if (depth == 1) config = FALSE;
            if (depth == finger) finger = 0;
            if (depth == pad) pad = 0;
            --depth;
            break;
        case 0xb0:
            // Bound feature offsets independently of Input. Large vendor
            // feature reports need not fit in our snapshot buffer.
            if (g.size && g.size <= 32 && g.count && g.count <= 2048 && features[g.id] <= PAD_BYTES * 8) {
                if (config && g.id && (v & 3) == 2) {
                    for (unsigned i = 0; i < g.count; ++i) {
                        UINT32 u = used ? usage[i < used ? i : used - 1] : (lo && lo + i <= hi ? lo + i : 0);
                        Field f = {features[g.id] + i * g.size, g.size, g.max};
                        if (u == 0xd0052 && !r->modeId) { r->modeId = g.id; r->mode = f; }
                        if (u == 0xd0057 && (!r->switchId || r->switchId == g.id)) { r->switchId = g.id; r->surface = f; }
                        if (u == 0xd0058 && (!r->switchId || r->switchId == g.id)) { r->switchId = g.id; r->buttonSwitch = f; }
                    }
                }
                features[g.id] += g.size * g.count;
            } else features[g.id] = PAD_BYTES * 8 + 1;
            break;
        case 0x80:
            if (!g.size || g.size > 32 || g.count > 2048 ||
                offsets[g.id] + g.size * g.count > PAD_BYTES * 8) return FALSE;
            for (unsigned i = 0; i < g.count; ++i) {
                Field f = {offsets[g.id], g.size, g.max};
                offsets[g.id] += g.size;
                if (!pad || (v & 7) != 2) continue;
                UINT32 u = used ? usage[i < used ? i : used - 1] : (lo && lo + i <= hi ? lo + i : 0);
                if (selected && r->id != g.id) return FALSE;
                selected = TRUE;
                r->id = g.id;
                if (u == 0xd0056) r->scan = f;
                if (u == 0xd0054) r->count = f;
                if (u == 0x90001) r->button = f;
                if (finger) {
                    Finger *t = &r->finger[r->fingers - 1];
                    if (u == 0xd0051) t->id = f;
                    if (u == 0xd0042) t->tip = f;
                    if (u == 0xd0047) t->confidence = f;
                    if (u == 0x10030) t->x = f;
                    if (u == 0x10031) t->y = f;
                }
            }
            break;
        }
        if (!(tag & 12)) used = lo = hi = 0;
    }
    if (r->modeId && features[r->modeId] <= (PAD_BYTES - 3) * 8)
        r->modeBytes = (features[r->modeId] + 7) / 8;
    if (r->switchId && features[r->switchId] <= (PAD_BYTES - 3) * 8 &&
        (r->surface.width || r->buttonSwitch.width))
        r->switchBytes = (features[r->switchId] + 7) / 8;
    if (r->fingers == 1 && (!r->scan.width || !r->finger[0].id.width)) return FALSE;
    r->bytes = (offsets[r->id] + 7) / 8;
    if (depth || sp || !selected || !r->count.width || !r->fingers || r->bytes > PAD_BYTES - 3) return FALSE;
    for (unsigned i = 0; i < r->fingers; ++i) {
        Finger *t = &r->finger[i];
        if (!t->tip.width || !t->x.width || !t->y.width || !t->x.max || !t->y.max) return FALSE;
    }
    return TRUE;
}

static BOOLEAN decode(const Report *r, const UINT8 *p, UINTN n, Frame *out)
{
    if (n != r->bytes || bits(p, r->count) > r->fingers) return FALSE;
    ZeroMem(out, sizeof(*out));
    out->button = bits(p, r->button) != 0;
    for (unsigned i = 0; i < r->fingers; ++i) {
        const Finger *f = &r->finger[i];
        if (!bits(p, f->tip)) continue;
        if (f->confidence.width && !bits(p, f->confidence)) continue;
        UINT32 x = bits(p, f->x), y = bits(p, f->y);
        if (x > f->x.max || y > f->y.max) return FALSE;
        out->x += (UINT32)((UINT64)x * 1000 / f->x.max);
        out->y += (UINT32)((UINT64)y * 1000 / f->y.max);
        ++out->contacts;
    }
    if (out->contacts > bits(p, r->count)) return FALSE;
    if (out->contacts) {
        out->x /= out->contacts;
        out->y /= out->contacts;
    }
    return TRUE;
}

typedef struct {
    BOOLEAN two, twoMoved, cancelled, secondary, down, active;
    UINT32 start;
    INT32 x, y, last;
    INT32 originX, originY, prevX, prevY;
    BOOLEAN moved, held, single;
} Gesture;

static PAD_EVENT update(Gesture *s, Frame f, UINT32 now, BOOLEAN native)
{
    PAD_EVENT e = {0};
    INT32 x = (INT32)f.x, y = (INT32)f.y;
    if (!f.contacts && !f.button) {
        e.right = s->two && !s->cancelled && !s->twoMoved && !s->secondary && now - s->start <= 280;
        e.left = native && s->single && !s->two && !s->cancelled && !s->moved &&
                 !s->held && !s->secondary && now - s->start <= 220;
        e.suppress = s->two || s->secondary;
        ZeroMem(s, sizeof(*s));
        return e;
    }
    if (!s->active) { s->start = now; s->active = TRUE; }
    if (native && f.contacts == 1 && !s->two && !s->cancelled) {
        if (!s->single) {
            s->single = TRUE;
            s->originX = s->prevX = x;
            s->originY = s->prevY = y;
        }
        if (x - s->originX > 15 || s->originX - x > 15 || y - s->originY > 15 || s->originY - y > 15)
            s->moved = TRUE;
        e.dx = x - s->prevX;
        e.dy = y - s->prevY;
        s->prevX = x;
        s->prevY = y;
    }
    if (f.contacts > 2) s->cancelled = TRUE;
    if (f.contacts == 2) {
        if (!s->two) {
            s->two = TRUE;
            s->x = x; s->last = s->y = y;
        }
        if (x - s->x > 35 || s->x - x > 35 || y - s->y > 35 || s->y - y > 35) s->twoMoved = TRUE;
        if (!f.button && !s->secondary && (y - s->last > 40 || s->last - y > 40)) {
            e.wheel = y > s->last ? -1 : 1;
            s->last = y;
        }
    }
    if (f.button && !s->down && !s->secondary && !s->cancelled &&
        (f.contacts == 2 || (f.contacts == 1 && x >= 650 && y >= 750))) {
        e.right = TRUE;
        s->secondary = TRUE;
    }
    if (f.button) s->held = TRUE;
    e.left = native && f.button && !s->two && !s->secondary && !s->cancelled;
    s->down = f.button;
    e.suppress = s->two || s->secondary;
    return e;
}

// Hybrid devices carry one finger per packet. Count is nonzero only on
// the first packet; scan time identifies the frame, not a wall clock.
typedef struct {
    UINT32 stamp, since, expected, received, ids[10];
    BOOLEAN seen;
    Frame sum;
} Hybrid;

typedef enum { INVALID_PACKET, WAIT_PACKET, DUPLICATE_PACKET, COMPLETE_FRAME } Result;

static Result assemble(Hybrid *h, const Report *r, const UINT8 *p, UINT32 now,
                       Frame *out, BOOLEAN *lost)
{
    const Finger *f = &r->finger[0];
    UINT32 stamp = bits(p, r->scan), id = bits(p, f->id), count = bits(p, r->count);
    BOOLEAN tip = bits(p, f->tip) != 0, button = bits(p, r->button) != 0;
    if (count > ARRAY_SIZE(h->ids)) return INVALID_PACKET;
    if (h->seen && now - h->since > 80 && h->expected != h->received) {
        *lost = TRUE;
        h->expected = h->received;
    }
    if (!h->seen || stamp != h->stamp) {
        if (h->seen && h->received < h->expected) *lost = TRUE;
        ZeroMem(h, sizeof(*h));
        h->seen = TRUE;
        h->stamp = stamp;
        h->since = now;
        h->expected = count;
        if (!count) {
            // A continuation without its first packet is not a release.
            *lost = TRUE;
            return DUPLICATE_PACKET;
        }
        h->sum.button = button;
    } else {
        if (h->received >= h->expected) return DUPLICATE_PACKET;
        for (unsigned i = 0; i < h->received; ++i)
            if (h->ids[i] == id) return DUPLICATE_PACKET;
        if (count) return INVALID_PACKET;
    }
    BOOLEAN conf = !f->confidence.width || bits(p, f->confidence) != 0;
    h->ids[h->received++] = id;
    if (tip && conf) {
        UINT32 x = bits(p, f->x), y = bits(p, f->y);
        if (x > f->x.max || y > f->y.max) return INVALID_PACKET;
        h->sum.x += (UINT32)((UINT64)x * 1000 / f->x.max);
        h->sum.y += (UINT32)((UINT64)y * 1000 / f->y.max);
        ++h->sum.contacts;
    }
    if (h->received < h->expected) return WAIT_PACKET;
    *out = h->sum;
    if (out->contacts) {
        out->x /= out->contacts;
        out->y /= out->contacts;
    }
    return COMPLETE_FRAME;
}

static Hybrid hybrid;
static EFI_HANDLE padHandle;
static EFI_I2C_IO_PROTOCOL *padIo;
static UINTN slave;
static UINT16 commandReg, dataReg;
static Report report;
static Gesture gesture;
static UINT32 failures;
static UINT16 inputReg, inputMax;
static BOOLEAN direct, directUseReg, directReadProbed, unlinkedOnly, switched, switchSaved, recoveryFailed, changed;
static UINT8 savedMode[PAD_BYTES], savedSwitch[PAD_BYTES];
static void restore(void);

BOOLEAN PadBindingsChanged(void) { BOOLEAN value = changed; changed = FALSE; return value; }
BOOLEAN PadActive(void) { return padHandle != NULL; }
BOOLEAN PadIsDirect(void) { return padHandle != NULL && direct; }

void PadStop(void)
{
    restore();
    padHandle = NULL;
    padIo = NULL;
    failures = 0;
    directUseReg = directReadProbed = FALSE;
    ZeroMem(&hybrid, sizeof(hybrid));
    ZeroMem(&gesture, sizeof(gesture));
}

static UINT16 word(const UINT8 *p)
{
    return (UINT16)(p[0] | ((UINT16)p[1] << 8));
}

// One synchronous combined transfer via the firmware's I/O queue.
// The first argument to QueueRequest is a slave *index*, not an address.
// When plen==0, issue a bare 1-op I2C READ per HID-over-I2C v1.0 Section 6.1.1.
static EFI_STATUS read_pad(UINT8 *prefix, UINT32 plen, UINT8 *out, UINT32 len)
{
    struct {
        EFI_I2C_REQUEST_PACKET request;
        EFI_I2C_OPERATION read;
    } packet;
    EFI_I2C_IO_PROTOCOL *io;
    if (EFI_ERROR(gBS->HandleProtocol(padHandle, &gEfiI2cIoProtocolGuid, (VOID **)&io)) ||
        io != padIo) return EFI_NOT_FOUND;
    const EFI_I2C_CONTROLLER_CAPABILITIES *cap = io->I2cControllerCapabilities;
    if (cap && ((cap->MaximumReceiveBytes && len > cap->MaximumReceiveBytes) ||
                (cap->MaximumTransmitBytes && plen > cap->MaximumTransmitBytes) ||
                (cap->MaximumTotalBytes && len + plen > cap->MaximumTotalBytes))) return EFI_BAD_BUFFER_SIZE;
    if (len) ZeroMem(out, len);
    if (!plen) {
        if (!len) return EFI_BAD_BUFFER_SIZE;
        packet.request.OperationCount = 1;
        packet.request.Operation[0].Flags = I2C_FLAG_READ;
        packet.request.Operation[0].LengthInBytes = len;
        packet.request.Operation[0].Buffer = out;
    } else {
        packet.request.OperationCount = len ? 2 : 1;
        packet.request.Operation[0].Flags = 0;
        packet.request.Operation[0].LengthInBytes = plen;
        packet.request.Operation[0].Buffer = prefix;
        packet.read.Flags = I2C_FLAG_READ;
        packet.read.LengthInBytes = len;
        packet.read.Buffer = out;
    }
    return io->QueueRequest(io, slave, NULL, &packet.request, NULL);
}

static BOOLEAN correct_controller(EFI_DEVICE_PATH_PROTOCOL *path, UINT32 pci)
{
    PCI_DEVICE_PATH *last = NULL;
    for (; !IsDevicePathEnd(path); path = NextDevicePathNode(path)) {
        if (DevicePathNodeLength(path) < sizeof(*path)) return FALSE;
        if (DevicePathType(path) == HARDWARE_DEVICE_PATH && DevicePathSubType(path) == HW_PCI_DP &&
            DevicePathNodeLength(path) == sizeof(PCI_DEVICE_PATH)) last = (PCI_DEVICE_PATH *)path;
    }
    return last && last->Device == (pci >> 16) && last->Function == (pci & 0xffff);
}

typedef struct {
    EFI_HANDLE handle;
    EFI_I2C_IO_PROTOCOL *io;
    UINTN index;
} PadRoute;

typedef struct {
    EFI_HANDLE parent;
    UINT32 config;
    BOOLEAN conflict;
    unsigned count;
    PadRoute items[16];
} PadRoutes;

static void collect(PadRoutes *routes, EFI_HANDLE handle, const PAD_CONFIG *cfg)
{
    EFI_DEVICE_PATH_PROTOCOL *path = DevicePathFromHandle(handle);
    EFI_HANDLE parent;
    EFI_I2C_ENUMERATE_PROTOCOL *bus;
    EFI_I2C_IO_PROTOCOL *io;
    if (!path || EFI_ERROR(gBS->HandleProtocol(handle, &gEfiI2cIoProtocolGuid, (VOID **)&io)) ||
        !io->DeviceGuid || !io->QueueRequest) return;
    if (!correct_controller(path, cfg->pci)) return;
    if (EFI_ERROR(gBS->LocateDevicePath(&gEfiI2cEnumerateProtocolGuid, &path, &parent)) ||
        EFI_ERROR(gBS->HandleProtocol(parent, &gEfiI2cEnumerateProtocolGuid, (VOID **)&bus))) return;
    const EFI_I2C_DEVICE *dev = NULL;
    for (unsigned j = 0; j < 128; ++j) {
        if (EFI_ERROR(bus->Enumerate(bus, &dev)) || !dev) break;
        if (!dev->DeviceGuid || !CompareGuid(io->DeviceGuid, dev->DeviceGuid) ||
            io->DeviceIndex != dev->DeviceIndex || !dev->SlaveAddressArray || dev->SlaveAddressCount > 32) continue;
        for (UINT32 i = 0; i < dev->SlaveAddressCount; ++i) {
            if (dev->SlaveAddressArray[i] != cfg->address) continue;
            // Address is already fixed by ACPI. A different parent or mux
            // configuration may reach an unrelated device at that address.
            if (!routes->count) {
                routes->parent = parent;
                routes->config = dev->I2cBusConfiguration;
            } else if (routes->parent != parent || routes->config != dev->I2cBusConfiguration) {
                routes->conflict = TRUE;
                continue;
            }
            BOOLEAN known = FALSE;
            for (unsigned k = 0; k < routes->count; ++k)
                if (routes->items[k].io == io) known = TRUE;
            if (known) continue;
            if (routes->count == ARRAY_SIZE(routes->items)) {
                routes->conflict = TRUE;
                continue;
            }
            PadRoute *route = &routes->items[routes->count++];
            route->handle = handle;
            route->io = io;
            route->index = i;
        }
    }
}

static BOOLEAN probe_layout(const PAD_CONFIG *cfg)
{
    UINT8 header[30] = {0}, reg[2] = {(UINT8)cfg->descriptor, (UINT8)(cfg->descriptor >> 8)};
    EFI_STATUS status = read_pad(reg, 2, header, sizeof(header));
    if (EFI_ERROR(status) || word(header) != 30 || word(header + 2) != 0x100) return FALSE;
    UINT16 bytes = word(header + 4);
    inputReg = word(header + 8);
    inputMax = word(header + 10);
    commandReg = word(header + 16);
    dataReg = word(header + 18);
    if (!bytes || bytes > 4096 || !word(header + 6) || !commandReg || !dataReg) return FALSE;
    UINT8 *desc = AllocatePool(bytes);
    if (!desc) return FALSE;
    status = read_pad(header + 6, 2, desc, bytes);
    BOOLEAN ready = !EFI_ERROR(status) && parse(desc, bytes, &report) &&
                    report.bytes + 2 + (report.id != 0) <= inputMax;
    FreePool(desc);
    return ready;
}

// HID over I2C GET_REPORT.
static EFI_STATUS get_report(unsigned type, unsigned id, unsigned bytes, UINT8 *raw)
{
    UINT8 req[7];
    unsigned i = 0;
    req[i++] = (UINT8)commandReg;
    req[i++] = (UINT8)(commandReg >> 8);
    req[i++] = (UINT8)((type << 4) | (id < 15 ? id : 15));
    req[i++] = 2;
    if (id >= 15) req[i++] = (UINT8)id;
    req[i++] = (UINT8)dataReg;
    req[i++] = (UINT8)(dataReg >> 8);
    return read_pad(req, i, raw, bytes + 2 + (id != 0));
}

// Read and preserve the whole feature. Change only the Input Mode bits.
static BOOLEAN mode_read(UINT8 *raw)
{
    EFI_STATUS status = get_report(3, report.modeId, report.modeBytes, raw);
    return !EFI_ERROR(status) && word(raw) == report.modeBytes + 3 && raw[2] == report.modeId;
}

static void set_bits(UINT8 *payload, Field f, UINT32 value)
{
    for (unsigned j = 0; j < f.width; ++j) {
        unsigned bit = f.bit + j;
        UINT8 *b = &payload[bit / 8];
        UINT8 mask = (UINT8)(1u << (bit % 8));
        if ((value >> j) & 1) *b |= mask;
        else *b &= (UINT8)~mask;
    }
}

static EFI_STATUS set_feature(unsigned id, const UINT8 *buf, unsigned n)
{
    UINT8 req[PAD_BYTES + 7];
    unsigned i = 0;
    req[i++] = (UINT8)commandReg;
    req[i++] = (UINT8)(commandReg >> 8);
    req[i++] = (UINT8)(0x30 | (id < 15 ? id : 15));
    req[i++] = 3; // SET_REPORT (Feature)
    if (id >= 15) req[i++] = (UINT8)id;
    req[i++] = (UINT8)dataReg;
    req[i++] = (UINT8)(dataReg >> 8);
    for (unsigned j = 0; j < n; ++j) req[i + j] = buf[j];
    return read_pad(req, i + n, NULL, 0);
}

static BOOLEAN mode_write(UINT32 mode)
{
    UINT8 next[PAD_BYTES] = {0}, verify[PAD_BYTES] = {0};
    unsigned n = report.modeBytes + 3;
    for (unsigned j = 0; j < n; ++j) next[j] = savedMode[j];
    set_bits(next + 3, report.mode, mode);
    if (EFI_ERROR(set_feature(report.modeId, next, n))) return FALSE;
    gBS->Stall(10000);
    return mode_read(verify) && bits(verify + 3, report.mode) == mode;
}

static void switch_enable(void)
{
    if (!report.switchId || !report.switchBytes) return;
    UINT8 next[PAD_BYTES] = {0};
    unsigned n = report.switchBytes + 3;
    EFI_STATUS status = get_report(3, report.switchId, report.switchBytes, savedSwitch);
    if (!EFI_ERROR(status) && word(savedSwitch) == n && savedSwitch[2] == report.switchId) {
        switchSaved = TRUE;
        for (unsigned j = 0; j < n; ++j) next[j] = savedSwitch[j];
    } else {
        switchSaved = FALSE;
        next[0] = (UINT8)n;
        next[1] = (UINT8)(n >> 8);
        next[2] = (UINT8)report.switchId;
    }
    if (report.surface.width) set_bits(next + 3, report.surface, 1);
    if (report.buttonSwitch.width) set_bits(next + 3, report.buttonSwitch, 1);
    if (!EFI_ERROR(set_feature(report.switchId, next, n))) gBS->Stall(5000);
}

static EFI_STATUS read_input_direct(UINT8 *raw)
{
    EFI_STATUS status;
    if (!directUseReg) {
        status = read_pad(NULL, 0, raw, inputMax);
        if (EFI_ERROR(status) && !directReadProbed && inputReg) {
            UINT8 reg[2] = {(UINT8)inputReg, (UINT8)(inputReg >> 8)};
            status = read_pad(reg, 2, raw, inputMax);
            if (!EFI_ERROR(status)) directUseReg = TRUE;
        }
    } else {
        UINT8 reg[2] = {(UINT8)inputReg, (UINT8)(inputReg >> 8)};
        status = read_pad(reg, 2, raw, inputMax);
    }
    if (!EFI_ERROR(status)) directReadProbed = TRUE;
    return status;
}

// Stop only the driver managing this I2C pointer child. Never disconnect
// its parent controller, the keyboard, or the system console splitter.
typedef struct { EFI_HANDLE child, driver, image; } Binding;
static Binding bindings[16];
static unsigned detached, expectedCount;
static EFI_HANDLE expected[16];

BOOLEAN PadOwnsHandle(EFI_HANDLE Handle)
{
    if (!padHandle || !direct || !Handle) return FALSE;
    if (Handle == padHandle) return TRUE;
    for (unsigned i = 0; i < expectedCount; ++i)
        if (expected[i] == Handle) return TRUE;
    return FALSE;
}

// Verify the actual pointer callbacks against the loaded image,
// without assuming stable firmware addresses.
static BOOLEAN pointer_image(EFI_HANDLE child, EFI_DRIVER_BINDING_PROTOCOL *db)
{
    EFI_LOADED_IMAGE_PROTOCOL *image = NULL;
    EFI_SIMPLE_POINTER_PROTOCOL *pointer = NULL;
    if (EFI_ERROR(gBS->HandleProtocol(db->ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&image)) ||
        !image || !image->ImageBase || !image->ImageSize) return FALSE;
    if (EFI_ERROR(gBS->HandleProtocol(child, &gEfiSimplePointerProtocolGuid, (VOID **)&pointer)) || !pointer)
        return FALSE;
    UINTN base = (UINTN)image->ImageBase, get = (UINTN)pointer->GetState, reset = (UINTN)pointer->Reset;
    return get >= base && get - base < image->ImageSize && reset >= base && reset - base < image->ImageSize;
}

// Disconnect only the SimplePointer edge from this pad to the virtual
// console. Never use the console itself as the controller to stop.
typedef struct { Binding owner; EFI_HANDLE target; } PointerLink;
static PointerLink links[16];
static unsigned linkCount;

static BOOLEAN inspect_link(EFI_HANDLE child, EFI_OPEN_PROTOCOL_INFORMATION_ENTRY *info,
                            UINTN count, PointerLink *link)
{
    EFI_HANDLE agent = NULL, target = NULL;
    BOOLEAN managed = FALSE;
    for (UINTN i = 0; i < count; ++i) {
        UINT32 a = info[i].Attributes;
        if (a & EFI_OPEN_PROTOCOL_EXCLUSIVE) return FALSE;
        if (!(a & (EFI_OPEN_PROTOCOL_BY_DRIVER | EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER))) continue;
        if (!info[i].AgentHandle || (agent && agent != info[i].AgentHandle)) return FALSE;
        agent = info[i].AgentHandle;
        if (a == EFI_OPEN_PROTOCOL_BY_DRIVER && info[i].ControllerHandle == child) managed = TRUE;
        else if (a == EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER && !target) target = info[i].ControllerHandle;
        else return FALSE;
    }
    if (!agent) return TRUE;
    EFI_DRIVER_BINDING_PROTOCOL *db = NULL;
    VOID *keyboard = NULL;
    if (!managed || !target || target == child ||
        (target != gST->ConsoleInHandle &&
         EFI_ERROR(gBS->HandleProtocol(target, &gEfiSimpleTextInProtocolGuid, &keyboard))) ||
        EFI_ERROR(gBS->HandleProtocol(agent, &gEfiDriverBindingProtocolGuid, (VOID **)&db)) ||
        !db || db->DriverBindingHandle != agent || !db->ImageHandle ||
        !pointer_image(target, db)) return FALSE;
    link->owner.child = child;
    link->owner.driver = agent;
    link->owner.image = db->ImageHandle;
    link->target = target;
    return TRUE;
}

// Verify actual protocol openings even if firmware reports success or
// partially removes the link before returning an error.
static BOOLEAN link_state(const PointerLink *link, BOOLEAN attached)
{
    EFI_OPEN_PROTOCOL_INFORMATION_ENTRY *info = NULL;
    UINTN count = 0;
    BOOLEAN owner = FALSE, edge = FALSE, busy = FALSE;
    if (EFI_ERROR(gBS->OpenProtocolInformation(link->owner.child, &gEfiSimplePointerProtocolGuid,
                                               &info, &count))) return FALSE;
    for (UINTN i = 0; i < count; ++i) {
        UINT32 a = info[i].Attributes;
        if (a & (EFI_OPEN_PROTOCOL_BY_DRIVER | EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER |
                 EFI_OPEN_PROTOCOL_EXCLUSIVE)) busy = TRUE;
        if (info[i].AgentHandle != link->owner.driver) continue;
        if (a == EFI_OPEN_PROTOCOL_BY_DRIVER && info[i].ControllerHandle == link->owner.child) owner = TRUE;
        if (a == EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER && info[i].ControllerHandle == link->target) edge = TRUE;
    }
    if (info) FreePool(info);
    return attached ? owner && edge : !busy;
}

static BOOLEAN inspect_route(Binding *b, PointerLink *link)
{
    EFI_GUID *types[] = {&gEfiI2cIoProtocolGuid, &gEfiSimplePointerProtocolGuid, &gEfiDevicePathProtocolGuid};
    VOID *iface;
    BOOLEAN safe = EFI_ERROR(gBS->HandleProtocol(b->child, &gEfiSimpleTextInputExProtocolGuid, &iface)) &&
                   EFI_ERROR(gBS->HandleProtocol(b->child, &gEfiAbsolutePointerProtocolGuid, &iface)) &&
                   EFI_ERROR(gBS->HandleProtocol(b->child, &gEfiSimpleTextInProtocolGuid, &iface));
    EFI_HANDLE reader = NULL;
    BOOLEAN multiple = FALSE;
    for (unsigned k = 0; k < ARRAY_SIZE(types); ++k) {
        EFI_OPEN_PROTOCOL_INFORMATION_ENTRY *info = NULL;
        UINTN count = 0;
        if (EFI_ERROR(gBS->OpenProtocolInformation(b->child, types[k], &info, &count))) {
            safe = FALSE;
            continue;
        }
        for (UINTN i = 0; i < count; ++i) {
            EFI_HANDLE agent = info[i].AgentHandle;
            EFI_DRIVER_BINDING_PROTOCOL *db = NULL;
            UINT32 attr = info[i].Attributes;
            BOOLEAN bound = agent && !EFI_ERROR(gBS->HandleProtocol(agent, &gEfiDriverBindingProtocolGuid, (VOID **)&db)) && db;
            if (k == 1) continue; // Pointer consumers are not the producer.
            if (attr & EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER) safe = FALSE;
            if (!(attr & EFI_OPEN_PROTOCOL_BY_DRIVER)) {
                if (attr & EFI_OPEN_PROTOCOL_EXCLUSIVE) safe = FALSE;
                if (!k && bound && attr == EFI_OPEN_PROTOCOL_GET_PROTOCOL) {
                    if (reader && reader != agent) multiple = TRUE;
                    reader = agent;
                }
                continue;
            }
            BOOLEAN producer = bound && db->ImageHandle && pointer_image(b->child, db);
            if (!bound || db->DriverBindingHandle != agent || !db->ImageHandle ||
                info[i].ControllerHandle != b->child || (b->driver && b->driver != agent) ||
                (k == 2 && !b->driver && (multiple || (reader && reader != agent) || (!reader && !producer)))) {
                safe = FALSE;
                continue;
            }
            b->driver = agent;
            b->image = db->ImageHandle;
        }
        if (k == 1 && !inspect_link(b->child, info, count, link)) safe = FALSE;
        if (info) FreePool(info);
    }
    if (link->target && (!b->driver || b->driver == link->owner.driver)) safe = FALSE;
    return safe;
}

static BOOLEAN i2c_unclaimed(const PadRoute *route)
{
    VOID *iface;
    EFI_OPEN_PROTOCOL_INFORMATION_ENTRY *info = NULL;
    UINTN count = 0;
    if (EFI_ERROR(gBS->HandleProtocol(route->handle, &gEfiI2cIoProtocolGuid, &iface)) || iface != route->io ||
        EFI_ERROR(gBS->OpenProtocolInformation(route->handle, &gEfiI2cIoProtocolGuid, &info, &count))) return FALSE;
    BOOLEAN idle = TRUE;
    for (UINTN i = 0; i < count; ++i)
        if (info[i].Attributes & (EFI_OPEN_PROTOCOL_BY_DRIVER | EFI_OPEN_PROTOCOL_EXCLUSIVE |
                                  EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER)) idle = FALSE;
    if (info) FreePool(info);
    return idle;
}

static BOOLEAN idle_route(const PadRoute *route)
{
    VOID *iface;
    if (!EFI_ERROR(gBS->HandleProtocol(route->handle, &gEfiSimplePointerProtocolGuid, &iface))) return FALSE;
    return i2c_unclaimed(route);
}

static BOOLEAN release_routes(const PadRoutes *routes)
{
    Binding plan[16] = {0};
    PointerLink consumers[16] = {0};
    BOOLEAN safe = TRUE;
    unlinkedOnly = FALSE;
    if (routes->count > ARRAY_SIZE(plan)) return FALSE;
    for (unsigned i = 0; i < routes->count; ++i) {
        plan[i].child = routes->items[i].handle;
        if (!inspect_route(&plan[i], &consumers[i])) safe = FALSE;
    }
    if (!safe) return FALSE;
    expectedCount = routes->count;
    for (unsigned i = 0; i < expectedCount; ++i) expected[i] = plan[i].child;
    for (unsigned i = 0; i < routes->count; ++i) {
        PointerLink *link = &consumers[i];
        if (!link->target) continue;
        if (!link_state(link, TRUE)) return FALSE;
        links[linkCount++] = *link;
        changed = TRUE;
        EFI_STATUS status = gBS->DisconnectController(link->owner.child, link->owner.driver, link->target);
        if (EFI_ERROR(status) || !link_state(link, FALSE)) return FALSE;
    }
    // A single Stop may remove multiple logical pointer interfaces.
    for (unsigned i = 0; i < routes->count; ++i) {
        Binding b = plan[i];
        if (!b.driver || idle_route(&routes->items[i])) continue;
        EFI_STATUS status = gBS->DisconnectController(b.child, b.driver, NULL);
        VOID *ptr;
        if (EFI_ERROR(status) && !EFI_ERROR(gBS->HandleProtocol(b.child, &gEfiSimplePointerProtocolGuid, &ptr))) {
            // Some OEM touchpad drivers do not implement Stop(). Once every
            // route is unlinked from ConSplitter and I2C has no driver lock,
            // nothing polls SimplePointer and we can safely drive Mode 3.
            if (!detached && linkCount == routes->count) {
                BOOLEAN ready = TRUE;
                for (unsigned j = 0; j < routes->count; ++j)
                    if (!i2c_unclaimed(&routes->items[j]) || !link_state(&links[j], FALSE)) ready = FALSE;
                if (ready) {
                    unlinkedOnly = TRUE;
                    return TRUE;
                }
            }
            return FALSE;
        }
        changed = TRUE;
        bindings[detached++] = b;
        if (EFI_ERROR(status)) return FALSE;
    }
    for (unsigned i = 0; i < routes->count; ++i)
        if (!detached || !idle_route(&routes->items[i])) return FALSE;
    return TRUE;
}

static void restore(void)
{
    if (direct) {
        for (unsigned drain = 0; drain < 8; ++drain) {
            UINT8 raw[PAD_BYTES] = {0};
            EFI_STATUS st = read_input_direct(raw);
            if (EFI_ERROR(st) || word(raw) == 0 || word(raw) == 0xffff || word(raw) == 2) break;
        }
    }
    if (switchSaved) {
        set_feature(report.switchId, savedSwitch, report.switchBytes + 3);
        switchSaved = FALSE;
    }
    if (switched) {
        BOOLEAN ok = FALSE;
        for (unsigned retry = 0; retry < 3 && !ok; ++retry) ok = mode_write(0);
        if (!ok) recoveryFailed = TRUE;
        switched = FALSE;
        if (direct && ok) {
            gBS->Stall(10000);
            for (unsigned drain = 0; drain < 8; ++drain) {
                UINT8 raw[PAD_BYTES] = {0};
                EFI_STATUS st = read_input_direct(raw);
                if (EFI_ERROR(st) || word(raw) == 0 || word(raw) == 0xffff || word(raw) == 2) break;
            }
        }
    }
    if (detached || linkCount) changed = TRUE;
    while (detached) {
        Binding b = bindings[--detached];
        EFI_HANDLE drivers[2] = {b.driver, NULL};
        gBS->ConnectController(b.child, drivers, NULL, FALSE);
        VOID *ptr;
        if (EFI_ERROR(gBS->HandleProtocol(b.child, &gEfiSimplePointerProtocolGuid, &ptr))) {
            drivers[0] = b.image;
            gBS->ConnectController(b.child, drivers, NULL, FALSE);
        }
        if (EFI_ERROR(gBS->HandleProtocol(b.child, &gEfiSimplePointerProtocolGuid, &ptr))) {
            gBS->ConnectController(b.child, NULL, NULL, FALSE);
            if (EFI_ERROR(gBS->HandleProtocol(b.child, &gEfiSimplePointerProtocolGuid, &ptr)))
                recoveryFailed = TRUE;
        }
    }
    while (linkCount) {
        PointerLink *link = &links[--linkCount];
        EFI_HANDLE drivers[2] = {link->owner.driver, NULL};
        if (!link_state(link, TRUE)) {
            gBS->ConnectController(link->owner.child, drivers, NULL, FALSE);
            if (!link_state(link, TRUE)) gBS->ConnectController(link->owner.child, NULL, NULL, FALSE);
        }
        if (!link_state(link, TRUE)) recoveryFailed = TRUE;
    }
    for (unsigned i = 0; i < expectedCount; ++i) {
        VOID *ptr;
        if (EFI_ERROR(gBS->HandleProtocol(expected[i], &gEfiSimplePointerProtocolGuid, &ptr)))
            recoveryFailed = TRUE;
    }
    expectedCount = 0;
    unlinkedOnly = FALSE;
    direct = FALSE;
}

static BOOLEAN activate(const PadRoutes *routes)
{
    if (!report.modeBytes) return TRUE; // Legacy snapshot-only path.
    if (!mode_read(savedMode)) return FALSE;
    UINT32 mode = bits(savedMode + 3, report.mode);
    if (mode == 3) return TRUE;
    if (mode != 0 || report.mode.width < 2 || inputMax < 3 || inputMax > PAD_BYTES ||
        report.mode.bit + report.mode.width > report.modeBytes * 8) return FALSE;
    if (!release_routes(routes)) return FALSE;
    switched = TRUE; // A failed transaction may still have reached the device.
    if (!mode_write(3)) return FALSE;
    switch_enable();
    direct = TRUE;
    for (unsigned drain = 0; drain < 8; ++drain) {
        UINT8 raw[PAD_BYTES] = {0};
        EFI_STATUS st = read_input_direct(raw);
        if (EFI_ERROR(st) || word(raw) == 0 || word(raw) == 0xffff || word(raw) == 2) break;
    }
    if (unlinkedOnly) {
        UINT8 verify[PAD_BYTES] = {0};
        gBS->Stall(30000);
        if (!mode_read(verify) || bits(verify + 3, report.mode) != 3) return FALSE;
    }
    return TRUE;
}

void PadStart(const PAD_CONFIG *cfg)
{
    EFI_HANDLE *handles;
    UINTN count;
    PadRoutes routes = {0};
    PadStop();
    if (recoveryFailed || !cfg || !cfg->valid) return;
    if (EFI_ERROR(gBS->LocateHandleBuffer(ByProtocol, &gEfiSimplePointerProtocolGuid, NULL, &count, &handles))) return;
    for (UINTN i = 0; i < count; ++i) collect(&routes, handles[i], cfg);
    FreePool(handles);
    if (routes.conflict || !routes.count) return;
    // Aliases share a physical target. Stop on the first verified layout.
    for (unsigned i = 0; i < routes.count; ++i) {
        const PadRoute *route = &routes.items[i];
        padHandle = route->handle;
        padIo = route->io;
        slave = route->index;
        if (probe_layout(cfg)) {
            if (!activate(&routes)) PadStop();
            return;
        }
        PadStop();
    }
}

// Read the input register only while this session owns the pointer.
PAD_EVENT PadPoll(UINT32 now)
{
    PAD_EVENT none = {0};
    if (!padHandle) return none;
    unsigned head = 2 + (report.id != 0), len = head + report.bytes;
    Frame f;
    none.left = direct && gesture.down && !gesture.two && !gesture.secondary;
    none.suppress = gesture.two || gesture.secondary;
    // Fetch a continuation immediately, but never spin on a cached snapshot.
    for (unsigned attempt = 0; attempt < 6; ++attempt) {
        UINT8 raw[PAD_BYTES] = {0};
        EFI_STATUS status = direct ? read_input_direct(raw) :
                                     get_report(1, report.id, report.bytes, raw);
        if (direct && !EFI_ERROR(status) && (word(raw) == 0 || word(raw) == 0xffff || word(raw) == 2))
            return none;
        if (direct && !EFI_ERROR(status) && word(raw) >= 3 && word(raw) <= inputMax &&
            report.id && raw[2] != report.id) {
            failures = 0;
            continue;
        }
        Result result = INVALID_PACKET;
        BOOLEAN lost = FALSE;
        if (!EFI_ERROR(status) && word(raw) == len && (!report.id || raw[2] == report.id)) {
            if (report.fingers == 1)
                result = assemble(&hybrid, &report, raw + head, now, &f, &lost);
            else if (decode(&report, raw + head, report.bytes, &f)) result = COMPLETE_FRAME;
        }
        if (lost || result == INVALID_PACKET) ZeroMem(&gesture, sizeof(gesture));
        if (lost) none.left = none.suppress = FALSE;
        if (result == INVALID_PACKET) {
            none.left = none.suppress = FALSE;
            ZeroMem(&hybrid, sizeof(hybrid));
            if (++failures >= 3 || EFI_ERROR(status)) PadStop();
            return none;
        }
        failures = 0;
        if (result == WAIT_PACKET) continue;
        if (result == DUPLICATE_PACKET) return none;
        return update(&gesture, f, now, direct);
    }
    return none;
}
