#include "platform.h"

enum {
    CPU_FPU = 1u << 0, CPU_TSC = 1u << 1, CPU_MSR = 1u << 2, CPU_PAE = 1u << 3,
    CPU_APIC = 1u << 4, CPU_SSE = 1u << 5, CPU_SSE2 = 1u << 6, CPU_SSE3 = 1u << 7,
    CPU_SSSE3 = 1u << 8, CPU_SSE41 = 1u << 9, CPU_SSE42 = 1u << 10, CPU_AVX = 1u << 11,
    CPU_AVX2 = 1u << 12, CPU_XSAVE = 1u << 13, CPU_NX = 1u << 14, CPU_SMEP = 1u << 15,
    CPU_SMAP = 1u << 16
};

static char vendor[13], brand[49];
static uint32_t family, model, stepping, logical_cpus, physical_cores;
static uint64_t feature_bits;

static void cpuid(uint32_t leaf, uint32_t subleaf, uint32_t out[4]) {
    __asm__ volatile("cpuid" : "=a"(out[0]), "=b"(out[1]), "=c"(out[2]), "=d"(out[3])
                     : "0"(leaf), "2"(subleaf));
}

static void store32(char *out, uint32_t value) {
    out[0] = (char)value;
    out[1] = (char)(value >> 8);
    out[2] = (char)(value >> 16);
    out[3] = (char)(value >> 24);
}

void cpu_init(void) {
    uint32_t r[4];
    cpuid(0, 0, r);
    uint32_t max_basic = r[0];
    store32(vendor, r[1]);
    store32(vendor + 4, r[3]);
    store32(vendor + 8, r[2]);
    vendor[12] = 0;
    cpuid(1, 0, r);
    uint32_t eax = r[0], ecx = r[2], edx = r[3];
    stepping = eax & 15;
    model = (eax >> 4) & 15;
    family = (eax >> 8) & 15;
    if (family == 15) family += (eax >> 20) & 255;
    if (family == 6 || family == 15) model += ((eax >> 16) & 15) << 4;
    logical_cpus = (r[1] >> 16) & 255;
    if (!logical_cpus) logical_cpus = 1;
    physical_cores = logical_cpus;
    if (max_basic >= 0xb) {
        uint32_t leaf = max_basic >= 0x1f ? 0x1f : 0xb;
        cpuid(leaf, 0, r);
        uint32_t threads = r[1] & 0xffff;
        cpuid(leaf, 1, r);
        uint32_t cores = r[1] & 0xffff;
        if (threads && cores) {
            logical_cpus = threads;
            physical_cores = cores;
        }
    } else if (max_basic >= 4) {
        cpuid(4, 0, r);
        physical_cores = ((r[0] >> 26) & 0x3f) + 1;
    }
    feature_bits = 0;
    if (edx & (1u << 0)) feature_bits |= CPU_FPU;
    if (edx & (1u << 4)) feature_bits |= CPU_TSC;
    if (edx & (1u << 5)) feature_bits |= CPU_MSR;
    if (edx & (1u << 6)) feature_bits |= CPU_PAE;
    if (edx & (1u << 9)) feature_bits |= CPU_APIC;
    if (edx & (1u << 25)) feature_bits |= CPU_SSE;
    if (edx & (1u << 26)) feature_bits |= CPU_SSE2;
    if (ecx & (1u << 0)) feature_bits |= CPU_SSE3;
    if (ecx & (1u << 9)) feature_bits |= CPU_SSSE3;
    if (ecx & (1u << 19)) feature_bits |= CPU_SSE41;
    if (ecx & (1u << 20)) feature_bits |= CPU_SSE42;
    if (ecx & (1u << 26)) feature_bits |= CPU_XSAVE;
    if (ecx & (1u << 28)) feature_bits |= CPU_AVX;
    cpuid(0x80000000u, 0, r);
    uint32_t max_extended = r[0];
    if (max_extended >= 0x80000001u) {
        cpuid(0x80000001u, 0, r);
        if (r[3] & (1u << 20)) feature_bits |= CPU_NX;
    }
    brand[0] = 0;
    if (max_extended >= 0x80000004u) {
        for (uint32_t leaf = 0x80000002u; leaf <= 0x80000004u; ++leaf) {
            cpuid(leaf, 0, r);
            store32(brand + (leaf - 0x80000002u) * 16, r[0]);
            store32(brand + (leaf - 0x80000002u) * 16 + 4, r[1]);
            store32(brand + (leaf - 0x80000002u) * 16 + 8, r[2]);
            store32(brand + (leaf - 0x80000002u) * 16 + 12, r[3]);
        }
        brand[48] = 0;
    }
    if (max_basic >= 7) {
        cpuid(7, 0, r);
        if (r[1] & (1u << 5)) feature_bits |= CPU_AVX2;
        if (r[1] & (1u << 7)) feature_bits |= CPU_SMEP;
        if (r[1] & (1u << 20)) feature_bits |= CPU_SMAP;
    }
    serial_text("SEVER NATIVE: CPU vendor=");
    serial_text(vendor);
    serial_text(" cpus=");
    serial_hex(logical_cpus);
    serial_text(" features=");
    serial_hex(feature_bits);
    serial_text("\r\n");
}

uint64_t cpu_features(void) { return feature_bits; }

static uint64_t rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

uint64_t cpu_tsc_mhz(void) {
    uint64_t start = rdtsc();
    uint64_t tick = timer_ticks();
    while (timer_ticks() < tick + 10) __asm__ volatile("pause");
    uint64_t end = rdtsc();
    return (end - start) / 100000;
}

static char *append(char *out, const char *text) {
    while (*text) *out++ = *text++;
    return out;
}

static char *append_number(char *out, uint64_t value) {
    char buf[21];
    return append(out, decimal(value, buf));
}

void cpu_report(void (*show)(const char *)) {
    char line[96];
    char *p = line;
    p = append(p, "CPU: ");
    p = append(p, vendor);
    const char *name = brand;
    while (*name == ' ') ++name;
    if (*name) { *p++ = ' '; p = append(p, name); }
    *p = 0;
    show(line);
    p = line;
    p = append(p, "Family "); p = append_number(p, family);
    p = append(p, " model "); p = append_number(p, model);
    p = append(p, " stepping "); p = append_number(p, stepping);
    p = append(p, ", cores: "); p = append_number(p, physical_cores);
    p = append(p, ", logical CPUs: "); p = append_number(p, logical_cpus);
    *p = 0;
    show(line);
    static const struct { uint32_t bit; const char *name; } names[] = {
        {CPU_FPU, "FPU"}, {CPU_TSC, "TSC"}, {CPU_MSR, "MSR"}, {CPU_PAE, "PAE"},
        {CPU_APIC, "APIC"}, {CPU_SSE, "SSE"}, {CPU_SSE2, "SSE2"}, {CPU_SSE3, "SSE3"},
        {CPU_SSSE3, "SSSE3"}, {CPU_SSE41, "SSE4.1"}, {CPU_SSE42, "SSE4.2"},
        {CPU_AVX, "AVX"}, {CPU_AVX2, "AVX2"}, {CPU_XSAVE, "XSAVE"}, {CPU_NX, "NX"},
        {CPU_SMEP, "SMEP"}, {CPU_SMAP, "SMAP"}
    };
    p = line;
    p = append(p, "Features:");
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (!(feature_bits & names[i].bit)) continue;
        *p++ = ' ';
        p = append(p, names[i].name);
    }
    *p = 0;
    show(line);
    p = line;
    p = append(p, "TSC: ");
    p = append_number(p, cpu_tsc_mhz());
    p = append(p, " MHz");
    *p = 0;
    show(line);
}
