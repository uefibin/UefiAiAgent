// Read-only ACPI DSDT parser for firmware using GNVS + TPD0. Never execute AML.
#include "PointerAcpi.h"
#include <IndustryStandard/Acpi20.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/BaseLib.h>

// Only accept literal SystemMemory regions and simple byte-aligned FieldUnits.
typedef const UINT8 *Bytes;
typedef struct {
    UINT64 base, size;
    UINT32 offset[14];
} Layout;
static const CHAR8 names[][5] = {
    "SDS0", "SDS1", "SDS2", "SDS3", "TPDT", "TPDM", "TPDB", "TPDH", "TPDS",
    "TPLT", "TPLM", "TPLB", "TPLH", "TPLS"
};

static BOOLEAN length(Bytes *cursor, Bytes end, UINT32 *value)
{
    Bytes p = *cursor;
    if (p >= end) return FALSE;
    UINT8 first = *p++, count = first >> 6;
    if ((UINTN)(end - p) < count || (count && (first & 0x30))) return FALSE;
    *value = first & (count ? 15 : 63);
    for (unsigned i = 0; i < count; ++i) *value |= (UINT32)*p++ << (4 + i * 8);
    *cursor = p;
    return TRUE;
}

static BOOLEAN literal(Bytes *cursor, Bytes end, UINT64 *value)
{
    Bytes p = *cursor;
    if (p >= end) return FALSE;
    UINT8 op = *p++;
    unsigned n = op == 0x0a ? 1 : op == 0x0b ? 2 : op == 0x0c ? 4 : op == 0x0e ? 8 : 0;
    if ((!n && op > 1) || (UINTN)(end - p) < n) return FALSE;
    *value = n ? 0 : op;
    for (unsigned i = 0; i < n; ++i) *value |= (UINT64)*p++ << (8 * i);
    *cursor = p;
    return TRUE;
}

static BOOLEAN fields(Bytes p, Bytes end, Layout *out)
{
    UINT32 size, bits = 0, seen = 0;
    Bytes start = p;
    if (!length(&p, end, &size) || size > (UINTN)(end - start) ||
        size < (UINTN)(p - start) + 5 || CompareMem(p, "GNVS", 4)) return FALSE;
    end = start + size;
    p += 5;
    while (p < end) {
        Bytes name = p;
        UINT32 width;
        if (*p == 0) ++p; // ReservedField
        else {
            if (end - p < 4 || (*p != '_' && (*p < 'A' || *p > 'Z'))) return FALSE;
            p += 4;
        }
        if (!length(&p, end, &width) || width > out->size * 8 - bits) return FALSE;
        if (*name) {
            for (unsigned i = 0; i < ARRAY_SIZE(names); ++i) {
                if (CompareMem(name, names[i], 4)) continue;
                if ((seen & (1u << i)) || (bits & 7) || width != (i == 7 || i == 12 ? 16 : 8)) return FALSE;
                out->offset[i] = bits / 8;
                seen |= 1u << i;
            }
        }
        bits += width;
    }
    return (seen & 0x1ff) == 0x1ff && (seen >> 9 == 31 || seen >> 9 == 0);
}

static BOOLEAN layout(Bytes aml, Bytes end, Layout *out)
{
    BOOLEAN found = FALSE;
    for (Bytes p = aml; end - p >= 9; ++p) {
        if (*p != 0x5b || CompareMem(p, "\x5b\x80GNVS\x00", 7)) continue;
        Bytes q = p + 7;
        if (found || !literal(&q, end, &out->base) || !literal(&q, end, &out->size) ||
            !out->base || !out->size || out->size > 0x100000 ||
            out->base > MAX_UINTN - out->size || end - q < 2 || q[0] != 0x5b || q[1] != 0x81)
            return FALSE;
        out->offset[9] = MAX_UINT32;
        if (!fields(q + 2, end, out)) return FALSE;
        found = TRUE;
    }
    return found;
}

// Recognize only If (TPDT == literal) { Store ("...", _HID) ... } inside
// a TPD0 Device with a PNP0C50 compatible ID. Do not infer missing addresses.
static BOOLEAN branch(Bytes aml, Bytes end, UINT8 type, UINT64 addr, UINT64 hid, PAD_CONFIG *pad)
{
    for (Bytes p = aml; end - p >= 9; ++p) {
        if (*p != 0x5b || p[1] != 0x82) continue;
        Bytes q = p + 2, start = q;
        UINT32 size;
        if (!length(&q, end, &size) || size > (UINTN)(end - start) ||
            size < (UINTN)(q - start) + 4 || CompareMem(q, "TPD0", 4)) continue;
        Bytes stop = start + size;
        if (!ScanMem8(q, stop - q, 0xa0)) continue;
        BOOLEAN compatible = FALSE;
        for (Bytes c = q; stop - c >= 14; ++c)
            if (!CompareMem(c, "\x08_CID\x0dPNP0C50", 14)) { compatible = TRUE; break; }
        if (!compatible) continue;
        for (; stop - q >= 8; ++q) {
            if (*q != 0xa0) continue;
            Bytes r = q + 1;
            UINT64 t, value;
            if (!length(&r, stop, &size) || size > (UINTN)(stop - q - 1) ||
                size < (UINTN)(r - q - 1) + 5 || CompareMem(r, "\x93TPDT", 5)) continue;
            Bytes limit = q + 1 + size;
            r += 5;
            if (!literal(&r, limit, &t) || t != type || limit - r < 15 || r[0] != 0x70 ||
                r[1] != 0x0d || CompareMem(r + 10, "\0_HID", 5)) continue;
            r += 15;
            BOOLEAN addressKnown = FALSE, hidKnown = FALSE;
            while (r < limit && *r == 0x70) {
                ++r;
                if (limit - r >= 8 && !CompareMem(r, "TPDHHID2", 8)) { hidKnown = TRUE; r += 8; }
                else if (limit - r >= 8 && !CompareMem(r, "TPDBBADR", 8)) { addressKnown = TRUE; r += 8; }
                else if (literal(&r, limit, &value) && limit - r >= 4) {
                    if (!CompareMem(r, "HID2", 4)) { hid = value; hidKnown = TRUE; }
                    else if (!CompareMem(r, "BADR", 4)) { addr = value; addressKnown = TRUE; }
                    else break;
                    r += 4;
                } else break;
            }
            if (pad && addressKnown && addr >= 8 && addr <= 0x77 && hidKnown && hid <= 0xffff) {
                pad->address = (UINT16)addr;
                pad->descriptor = (UINT16)hid;
                pad->valid = TRUE;
            }
            return TRUE;
        }
    }
    return FALSE;
}

// Resolve a unique literal PCI _ADR inside the selected I2Cn device.
static BOOLEAN controller(Bytes aml, Bytes end, unsigned number, PAD_CONFIG *pad)
{
    CHAR8 name[] = "I2C0";
    name[3] += (CHAR8)number;
    BOOLEAN found = FALSE;
    for (Bytes p = aml; end - p >= 7; ++p) {
        if (p[0] != 0x5b || p[1] != 0x82) continue;
        Bytes q = p + 2;
        UINT32 size;
        if (!length(&q, end, &size) || size > (UINTN)(end - p - 2) ||
            size < (UINTN)(q - p - 2) + 4 || CompareMem(q, name, 4)) continue;
        Bytes stop = p + 2 + size;
        for (q += 4; stop - q >= 6; ++q) {
            if (CompareMem(q, "\x08_ADR", 5)) continue;
            Bytes value = q + 5;
            UINT64 adr;
            if (!literal(&value, stop, &adr) || adr > 0x1f0007 || (adr & 0xffff) > 7) return FALSE;
            if (found && pad->pci != adr) return FALSE;
            pad->pci = (UINT32)adr;
            found = TRUE;
        }
    }
    return found;
}

static BOOLEAN nvs_range(UINT64 base, UINT64 size)
{
    UINTN bytes = 0, key, stride = 0;
    UINT32 version;
    BOOLEAN ok = FALSE;
    if (gBS->GetMemoryMap(&bytes, NULL, &key, &stride, &version) != EFI_BUFFER_TOO_SMALL ||
        !bytes || bytes > 16 * 1024 * 1024) return FALSE;
    bytes += 4096;
    EFI_MEMORY_DESCRIPTOR *map = AllocatePool(bytes);
    if (!map) return FALSE;
    if (!EFI_ERROR(gBS->GetMemoryMap(&bytes, map, &key, &stride, &version)) &&
        stride >= sizeof(*map) && stride <= bytes) {
        for (UINTN i = 0; i <= bytes - stride; i += stride) {
            EFI_MEMORY_DESCRIPTOR *d = (VOID *)((UINT8 *)map + i);
            if (d->Type != EfiACPIMemoryNVS || (d->Attribute & EFI_MEMORY_RP) ||
                base < d->PhysicalStart || d->NumberOfPages > (MAX_UINT64 >> 12)) continue;
            UINT64 span = d->NumberOfPages << 12;
            if (size <= span && base - d->PhysicalStart <= span - size) { ok = TRUE; break; }
        }
    }
    FreePool(map);
    return ok;
}

void PointerAcpiDetect(PAD_CONFIG *pad)
{
    if (!pad) return;
    ZeroMem(pad, sizeof(*pad));
    EFI_ACPI_DESCRIPTION_HEADER *table = (VOID *)EfiLocateFirstAcpiTable(SIGNATURE_32('D', 'S', 'D', 'T'));
    if (!table || table->Signature != SIGNATURE_32('D', 'S', 'D', 'T') ||
        table->Length < sizeof(*table) || table->Length > 16 * 1024 * 1024 ||
        CalculateSum8((UINT8 *)table, table->Length)) {
        return;
    }
    Bytes aml = (Bytes)(table + 1), end = (Bytes)table + table->Length;
    Layout config = {0};
    if (!layout(aml, end, &config) || !nvs_range(config.base, config.size)) return;
    volatile UINT8 *data = (volatile UINT8 *)(UINTN)config.base;
    UINT32 v[14] = {0};
    unsigned count = config.offset[9] == MAX_UINT32 ? 9 : 14;
    for (unsigned i = 0; i < count; ++i) {
        v[i] = data[config.offset[i]];
        if (i == 7 || i == 12) v[i] |= (UINT32)data[config.offset[i] + 1] << 8;
    }
    unsigned active = 0, selected = 0;
    for (unsigned i = 0; i < 4; ++i)
        if (v[4] && (v[i] & 1)) {
            selected = i;
            ++active;
        }
    if (active != 1 || !controller(aml, end, selected, pad)) return;
    branch(aml, end, (UINT8)v[4], v[6], v[7], pad);
}
