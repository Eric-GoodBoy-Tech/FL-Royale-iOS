/*
 * shim_dl.c -- dl_iterate_phdr() for Darwin.
 *
 * REAL implementation built on the dyld image list
 * (_dyld_image_count/_dyld_get_image_header/_dyld_get_image_name/
 * _dyld_get_image_vmaddr_slide).  Every Mach-O segment that is not __PAGEZERO
 * is reported as one PT_LOAD, with p_vaddr already slid (glibc/bionic both
 * report relocated addresses and put the slide in dlpi_addr).
 *
 * Caveat that matters for this port: objects mapped by elf_load_macos are NOT
 * dyld images, so they are invisible here unless they are registered with
 * bionic_shim_register_elf_module() (or listed in $BIONIC_SHIM_ELF_MODULES).
 */
#include "shim_internal.h"
#include "bionic_shim.h"

#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SHIM_PT_LOAD 1
#define SHIM_PF_X 1
#define SHIM_PF_W 2
#define SHIM_PF_R 4

typedef struct {
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} __attribute__((packed)) ShimPhdr;

/* bionic/glibc layout of struct dl_phdr_info (aarch64). */
struct shim_dl_phdr_info {
    uint64_t dlpi_addr;
    const char *dlpi_name;
    const ShimPhdr *dlpi_phdr;
    uint16_t dlpi_phnum;
    /* implicit 6 bytes of padding, matching ElfW(Half) followed by u64 */
    uint64_t dlpi_adds;
    uint64_t dlpi_subs;
    size_t dlpi_tls_modid;
    void *dlpi_tls_data;
};

typedef int (*ShimPhdrCallback)(struct shim_dl_phdr_info *info, size_t size, void *data);

#define SHIM_MAX_PHDRS 128

/* ---- extra ELF modules (objects mapped by our own ELF loader) ------------- */
#define SHIM_MODULE_MAX 16

typedef struct {
    uintptr_t base;
    char name[256];
    const ShimPhdr *phdrs;
    int phnum;
    uint64_t memsz;
    ShimPhdr synth;
} ShimModule;

static ShimModule g_modules[SHIM_MODULE_MAX];
static int g_nmodules;
static int g_modules_scanned;
static pthread_mutex_t g_modules_lock = PTHREAD_MUTEX_INITIALIZER;

int bionic_shim_register_elf_module(uintptr_t base, const char *name,
                                    const void *phdrs, int phnum, uint64_t memsz) {
    int slot = -1, i;
    pthread_mutex_lock(&g_modules_lock);
    for (i = 0; i < g_nmodules; i++)
        if (g_modules[i].base == base) { slot = i; break; }
    if (slot < 0) {
        if (g_nmodules >= SHIM_MODULE_MAX) { pthread_mutex_unlock(&g_modules_lock); return -1; }
        slot = g_nmodules++;
        memset(&g_modules[slot], 0, sizeof(g_modules[slot]));
    }
    g_modules[slot].base = base;
    snprintf(g_modules[slot].name, sizeof(g_modules[slot].name), "%s", name ? name : "<elf>");
    g_modules[slot].memsz = memsz;
    if (phdrs && phnum > 0) {
        g_modules[slot].phdrs = (const ShimPhdr *)phdrs;
        g_modules[slot].phnum = phnum;
    } else {
        g_modules[slot].synth.p_type = SHIM_PT_LOAD;
        g_modules[slot].synth.p_flags = SHIM_PF_R | SHIM_PF_W | SHIM_PF_X;
        g_modules[slot].synth.p_vaddr = base;
        g_modules[slot].synth.p_memsz = memsz;
        g_modules[slot].synth.p_align = 0x4000;
        g_modules[slot].phdrs = &g_modules[slot].synth;
        g_modules[slot].phnum = 1;
    }
    pthread_mutex_unlock(&g_modules_lock);
    return 0;
}

/* $BIONIC_SHIM_ELF_MODULES="name=base,size;name=base,size" (base may be 0x..) */
static void scan_env_modules(void) {
    const char *spec;
    char *dup, *ent, *save = NULL;
    pthread_mutex_lock(&g_modules_lock);
    if (g_modules_scanned) { pthread_mutex_unlock(&g_modules_lock); return; }
    g_modules_scanned = 1;
    pthread_mutex_unlock(&g_modules_lock);

    spec = getenv("BIONIC_SHIM_ELF_MODULES");
    if (!spec || !spec[0]) return;
    dup = strdup(spec);
    if (!dup) return;
    for (ent = strtok_r(dup, ";", &save); ent; ent = strtok_r(NULL, ";", &save)) {
        char *eq = strchr(ent, '=');
        char *comma;
        uintptr_t base;
        uint64_t size = 0;
        if (!eq) continue;
        *eq = '\0';
        comma = strchr(eq + 1, ',');
        if (comma) { *comma = '\0'; size = strtoull(comma + 1, NULL, 0); }
        base = (uintptr_t)strtoull(eq + 1, NULL, 0);
        if (base) bionic_shim_register_elf_module(base, ent, NULL, 0, size);
    }
    free(dup);
}

static uint32_t mach_prot_to_pf(int prot) {
    uint32_t pf = 0;
    if (prot & VM_PROT_READ) pf |= SHIM_PF_R;
    if (prot & VM_PROT_WRITE) pf |= SHIM_PF_W;
    if (prot & VM_PROT_EXECUTE) pf |= SHIM_PF_X;
    return pf;
}

static int emit_image(uint32_t index, ShimPhdrCallback cb, void *data,
                      uint64_t adds, uint64_t subs) {
    const struct mach_header_64 *mh;
    const uint8_t *lc;
    uint32_t i;
    int slide;
    ShimPhdr phdrs[SHIM_MAX_PHDRS];
    int np = 0;
    struct shim_dl_phdr_info info;
    const char *name;
    int rc;

    mh = (const struct mach_header_64 *)_dyld_get_image_header(index);
    if (!mh || mh->magic != MH_MAGIC_64) return 0;
    slide = _dyld_get_image_vmaddr_slide(index);
    name = _dyld_get_image_name(index);

    lc = (const uint8_t *)mh + sizeof(struct mach_header_64);
    for (i = 0; i < mh->ncmds && np < SHIM_MAX_PHDRS; i++) {
        const struct load_command *cmd = (const struct load_command *)lc;
        if (cmd->cmdsize < sizeof(struct load_command)) break;
        if (cmd->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *sg = (const struct segment_command_64 *)cmd;
            if (sg->vmsize == 0) { lc += cmd->cmdsize; continue; }
            if (sg->initprot == 0) { lc += cmd->cmdsize; continue; }   /* __PAGEZERO */
            phdrs[np].p_type = SHIM_PT_LOAD;
            phdrs[np].p_flags = mach_prot_to_pf(sg->initprot);
            phdrs[np].p_offset = sg->fileoff;
            phdrs[np].p_vaddr = (uint64_t)((int64_t)sg->vmaddr + slide);
            phdrs[np].p_paddr = phdrs[np].p_vaddr;
            phdrs[np].p_filesz = sg->filesize;
            phdrs[np].p_memsz = sg->vmsize;
            phdrs[np].p_align = 0x4000;   /* segment_command_64 has no align field */
            np++;
        }
        lc += cmd->cmdsize;
    }

    memset(&info, 0, sizeof(info));
    info.dlpi_addr = (uint64_t)(int64_t)slide;
    info.dlpi_name = name ? name : "";
    info.dlpi_phdr = phdrs;
    info.dlpi_phnum = (uint16_t)np;
    info.dlpi_adds = adds;
    info.dlpi_subs = subs;
    rc = cb(&info, sizeof(info), data);
    return rc;
}

SHIM_EXPORT int dl_iterate_phdr(ShimPhdrCallback callback, void *data) {
    uint32_t i, n;
    int rc;
    int k;

    if (!callback) return 0;
    scan_env_modules();

    n = _dyld_image_count();
    for (i = 0; i < n; i++) {
        rc = emit_image(i, callback, data, n, 0);
        if (rc != 0) return rc;
    }

    /* then the ELF objects that our own loader mapped outside dyld */
    pthread_mutex_lock(&g_modules_lock);
    for (k = 0; k < g_nmodules; k++) {
        struct shim_dl_phdr_info info;
        memset(&info, 0, sizeof(info));
        info.dlpi_addr = g_modules[k].base;
        info.dlpi_name = g_modules[k].name;
        info.dlpi_phdr = g_modules[k].phdrs;
        info.dlpi_phnum = (uint16_t)g_modules[k].phnum;
        info.dlpi_adds = n;
        info.dlpi_subs = 0;
        rc = callback(&info, sizeof(info), data);
        pthread_mutex_unlock(&g_modules_lock);
        if (rc != 0) return rc;
        pthread_mutex_lock(&g_modules_lock);
    }
    pthread_mutex_unlock(&g_modules_lock);
    return 0;
}
