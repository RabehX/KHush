/* SPDX-License-Identifier: GPL-3.0-or-later */

#define _GNU_SOURCE
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

struct elf_view {
    const char       *path;
    const uint8_t    *base;
    size_t            size;
    const Elf64_Ehdr *ehdr;
    const Elf64_Shdr *shdrs;
    uint32_t          shnum;
    uint32_t          shstrndx;
    const char       *shstrtab;
    size_t            shstrtab_sz;
    const Elf64_Sym  *syms;
    size_t            sym_cnt;
    const char       *strtab;
    size_t            strtab_sz;
};

struct vml_sym_entry {
    const char *name;
    uint64_t    value;
    uint8_t     bind;
};

struct vml_sym_table {
    struct vml_sym_entry *slots;
    size_t                mask;
    size_t                count;
};

static uint64_t fnv1a_hash(const char *s)
{
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint64_t)*p;
        h *= 1099511628211ULL;
    }
    return h;
}

static int file_section_bounds_ok(const struct elf_view *v, const Elf64_Shdr *sh)
{
    if (sh->sh_type == SHT_NOBITS) return 0;
    if (sh->sh_offset > v->size) return 0;
    if (sh->sh_size > v->size - sh->sh_offset) return 0;
    return 1;
}

static int license_is_gpl_compatible(const char *license)
{
    if (!license) return 0;
    return strcmp(license, "GPL") == 0 ||
           strcmp(license, "GPL v2") == 0 ||
           strcmp(license, "GPL and additional rights") == 0 ||
           strcmp(license, "Dual BSD/GPL") == 0 ||
           strcmp(license, "Dual MIT/GPL") == 0 ||
           strcmp(license, "Dual MPL/GPL") == 0;
}

static const char *section_name(const struct elf_view *v, uint32_t idx)
{
    if (idx >= v->shnum) return "";
    uint32_t off = v->shdrs[idx].sh_name;
    if (off >= v->shstrtab_sz) return "";
    return v->shstrtab + off;
}

static int find_section(const struct elf_view *v, const char *name, uint32_t *idx_out)
{
    for (uint32_t i = 0; i < v->shnum; i++) {
        if (strcmp(section_name(v, i), name) == 0) {
            if (idx_out) *idx_out = i;
            return 1;
        }
    }
    return 0;
}

static const char *sym_name(const struct elf_view *v, const Elf64_Sym *s)
{
    if (!s || s->st_name >= v->strtab_sz) return "";
    return v->strtab + s->st_name;
}

static void elf_close(struct elf_view *v)
{
    if (v->base && v->base != MAP_FAILED && v->size > 0) {
        munmap((void *)v->base, v->size);
    }
    memset(v, 0, sizeof(*v));
}

static int elf_open(const char *path, int is_module, struct elf_view *v)
{
    memset(v, 0, sizeof(*v));
    v->path = path;

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "FAIL: open %s: %s\n", path, strerror(errno));
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(Elf64_Ehdr)) {
        fprintf(stderr, "FAIL: invalid file size for %s\n", path);
        close(fd);
        return -1;
    }
    size_t sz = (size_t)st.st_size;
    void *map = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) {
        fprintf(stderr, "FAIL: mmap %s: %s\n", path, strerror(errno));
        return -1;
    }

    v->base = (const uint8_t *)map;
    v->size = sz;
    v->ehdr = (const Elf64_Ehdr *)v->base;

    if (memcmp(v->ehdr->e_ident, ELFMAG, SELFMAG) != 0 ||
        v->ehdr->e_ident[EI_CLASS] != ELFCLASS64 ||
        v->ehdr->e_ident[EI_DATA] != ELFDATA2LSB) {
        fprintf(stderr, "FAIL: %s is not a little-endian ELF64 file\n", path);
        goto fail;
    }

    if (v->ehdr->e_machine != EM_AARCH64) {
        fprintf(stderr, "FAIL: %s e_machine=%u (expected EM_AARCH64=%u)\n",
                path, (unsigned)v->ehdr->e_machine, (unsigned)EM_AARCH64);
        goto fail;
    }

    if (is_module) {
        if (v->ehdr->e_type != ET_REL) {
            fprintf(stderr, "FAIL: %s e_type=%u (expected ET_REL)\n",
                    path, (unsigned)v->ehdr->e_type);
            goto fail;
        }
    } else if (v->ehdr->e_type != ET_EXEC && v->ehdr->e_type != ET_DYN) {
        fprintf(stderr, "FAIL: %s e_type=%u (expected ET_EXEC or ET_DYN)\n",
                path, (unsigned)v->ehdr->e_type);
        goto fail;
    }

    if (v->ehdr->e_shentsize != sizeof(Elf64_Shdr) ||
        v->ehdr->e_shoff == 0 || v->ehdr->e_shoff > sz) {
        fprintf(stderr, "FAIL: %s invalid section header table\n", path);
        goto fail;
    }

    if (sz - v->ehdr->e_shoff < sizeof(Elf64_Shdr)) {
        fprintf(stderr, "FAIL: %s truncated section header table\n", path);
        goto fail;
    }

    v->shdrs = (const Elf64_Shdr *)(v->base + v->ehdr->e_shoff);
    v->shnum = v->ehdr->e_shnum;
    if (v->shnum == 0) {
        if (v->shdrs[0].sh_size > UINT32_MAX) {
            fprintf(stderr, "FAIL: %s invalid extended shnum\n", path);
            goto fail;
        }
        v->shnum = (uint32_t)v->shdrs[0].sh_size;
    }
    if (v->shnum == 0 || (size_t)v->shnum > (sz - v->ehdr->e_shoff) / sizeof(Elf64_Shdr)) {
        fprintf(stderr, "FAIL: %s section header table out of bounds\n", path);
        goto fail;
    }

    v->shstrndx = v->ehdr->e_shstrndx;
    if (v->shstrndx == SHN_XINDEX) {
        v->shstrndx = v->shdrs[0].sh_link;
    }
    if (v->shstrndx >= v->shnum ||
        v->shdrs[v->shstrndx].sh_type != SHT_STRTAB ||
        !file_section_bounds_ok(v, &v->shdrs[v->shstrndx]) ||
        v->shdrs[v->shstrndx].sh_size == 0) {
        fprintf(stderr, "FAIL: %s invalid shstrtab\n", path);
        goto fail;
    }
    v->shstrtab    = (const char *)(v->base + v->shdrs[v->shstrndx].sh_offset);
    v->shstrtab_sz = (size_t)v->shdrs[v->shstrndx].sh_size;
    if (v->shstrtab[v->shstrtab_sz - 1] != '\0') {
        fprintf(stderr, "FAIL: %s shstrtab not NUL-terminated\n", path);
        goto fail;
    }

    const Elf64_Shdr *sym_sh = NULL;
    for (uint32_t i = 0; i < v->shnum; i++) {
        if (v->shdrs[i].sh_type == SHT_SYMTAB) {
            sym_sh = &v->shdrs[i];
            break;
        }
    }
    if (!sym_sh || sym_sh->sh_entsize != sizeof(Elf64_Sym) || !file_section_bounds_ok(v, sym_sh) ||
        sym_sh->sh_link >= v->shnum) {
        fprintf(stderr, "FAIL: %s missing or malformed SHT_SYMTAB\n", path);
        goto fail;
    }

    const Elf64_Shdr *str_sh = &v->shdrs[sym_sh->sh_link];
    if (str_sh->sh_type != SHT_STRTAB || !file_section_bounds_ok(v, str_sh) || str_sh->sh_size == 0) {
        fprintf(stderr, "FAIL: %s missing or malformed linked SHT_STRTAB\n", path);
        goto fail;
    }

    v->syms      = (const Elf64_Sym *)(v->base + sym_sh->sh_offset);
    v->sym_cnt   = (size_t)(sym_sh->sh_size / sizeof(Elf64_Sym));
    v->strtab    = (const char *)(v->base + str_sh->sh_offset);
    v->strtab_sz = (size_t)str_sh->sh_size;
    if (v->strtab[v->strtab_sz - 1] != '\0') {
        fprintf(stderr, "FAIL: %s strtab not NUL-terminated\n", path);
        goto fail;
    }

    return 0;

fail:
    elf_close(v);
    return -1;
}

static int build_vmlinux_table(const struct elf_view *vml, struct vml_sym_table *tbl)
{
    memset(tbl, 0, sizeof(*tbl));

    size_t def_cnt = 0;
    for (size_t i = 1; i < vml->sym_cnt; i++) {
        const Elf64_Sym *s = &vml->syms[i];
        if (s->st_shndx == SHN_UNDEF || s->st_shndx == SHN_COMMON) continue;
        unsigned char bind = ELF64_ST_BIND(s->st_info);
        if (bind != STB_GLOBAL && bind != STB_WEAK) continue;
        if (s->st_name == 0 || s->st_name >= vml->strtab_sz) continue;
        if (vml->strtab[s->st_name] == '\0') continue;
        def_cnt++;
    }

    if (def_cnt == 0) {
        fprintf(stderr, "FAIL: vmlinux has zero STB_GLOBAL/STB_WEAK defined symbols\n");
        return -1;
    }

    size_t cap = 1024;
    while (cap < def_cnt * 2) {
        if (cap > (SIZE_MAX >> 1)) {
            fprintf(stderr, "FAIL: symbol table size overflow\n");
            return -1;
        }
        cap <<= 1;
    }

    tbl->slots = calloc(cap, sizeof(struct vml_sym_entry));
    if (!tbl->slots) {
        fprintf(stderr, "FAIL: out of memory allocating vmlinux symbol table\n");
        return -1;
    }
    tbl->mask = cap - 1;

    for (size_t i = 1; i < vml->sym_cnt; i++) {
        const Elf64_Sym *s = &vml->syms[i];
        if (s->st_shndx == SHN_UNDEF || s->st_shndx == SHN_COMMON) continue;
        unsigned char bind = ELF64_ST_BIND(s->st_info);
        if (bind != STB_GLOBAL && bind != STB_WEAK) continue;
        const char *name = sym_name(vml, s);
        if (!name[0]) continue;

        size_t pos = (size_t)fnv1a_hash(name) & tbl->mask;
        for (;;) {
            struct vml_sym_entry *e = &tbl->slots[pos];
            if (!e->name) {
                e->name  = name;
                e->value = (uint64_t)s->st_value;
                e->bind  = (uint8_t)bind;
                tbl->count++;
                break;
            }
            if (strcmp(e->name, name) == 0) {

                if (bind == STB_GLOBAL && e->bind != STB_GLOBAL) {
                    e->value = (uint64_t)s->st_value;
                    e->bind  = (uint8_t)bind;
                }
                break;
            }
            pos = (pos + 1) & tbl->mask;
        }
    }

    return 0;
}

static const struct vml_sym_entry *lookup_vmlinux_sym(const struct vml_sym_table *tbl,
                                                      const char *name)
{
    size_t pos = (size_t)fnv1a_hash(name) & tbl->mask;
    for (;;) {
        const struct vml_sym_entry *e = &tbl->slots[pos];
        if (!e->name) return NULL;
        if (strcmp(e->name, name) == 0) return e;
        pos = (pos + 1) & tbl->mask;
    }
}

static int check_versions_sections(const struct elf_view *mod)
{
    int errs = 0;
    uint32_t vers_idx = 0;
    if (!find_section(mod, "__versions", &vers_idx)) {
        fprintf(stderr, "FAIL: missing __versions section\n");
        errs++;
    } else {
        const Elf64_Shdr *vsh = &mod->shdrs[vers_idx];
        if (vsh->sh_type != SHT_PROGBITS || (vsh->sh_flags & SHF_ALLOC) == 0) {
            fprintf(stderr, "FAIL: __versions must be SHT_PROGBITS with SHF_ALLOC (type=%u flags=0x%llx)\n",
                    (unsigned)vsh->sh_type, (unsigned long long)vsh->sh_flags);
            errs++;
        } else if (vsh->sh_size != 0) {
            fprintf(stderr, "FAIL: __versions sh_size=%llu (expected 0 for KMI-agnostic modversions)\n",
                    (unsigned long long)vsh->sh_size);
            errs++;
        } else {
            printf("[OK] __versions present with SHF_ALLOC and sh_size=0\n");
        }
    }

    uint32_t ext_crc_idx = 0, ext_name_idx = 0;
    int has_ext_crc  = find_section(mod, "__version_ext_crcs", &ext_crc_idx);
    int has_ext_name = find_section(mod, "__version_ext_names", &ext_name_idx);
    if (has_ext_crc != has_ext_name) {
        fprintf(stderr, "FAIL: mismatched __version_ext_crcs / __version_ext_names presence\n");
        errs++;
    } else if (has_ext_crc) {
        const Elf64_Shdr *csh = &mod->shdrs[ext_crc_idx];
        const Elf64_Shdr *nsh = &mod->shdrs[ext_name_idx];
        if (csh->sh_type != SHT_PROGBITS || (csh->sh_flags & SHF_ALLOC) == 0) {
            fprintf(stderr, "FAIL: __version_ext_crcs must be SHT_PROGBITS with SHF_ALLOC\n");
            errs++;
        } else if (nsh->sh_type != SHT_PROGBITS || (nsh->sh_flags & SHF_ALLOC) == 0 ||
                   !file_section_bounds_ok(mod, nsh)) {
            fprintf(stderr, "FAIL: __version_ext_names must be valid SHT_PROGBITS with SHF_ALLOC\n");
            errs++;
        } else if (csh->sh_size != 0) {
            fprintf(stderr, "FAIL: __version_ext_crcs sh_size=%llu (expected 0)\n",
                    (unsigned long long)csh->sh_size);
            errs++;
        } else {
            printf("[OK] __version_ext_crcs present with SHF_ALLOC and sh_size=0\n");
        }
    }

    return errs;
}

static int check_this_module_section(const struct elf_view *mod)
{
    int errs = 0;
    uint32_t mod_idx = 0;
    if (!find_section(mod, ".gnu.linkonce.this_module", &mod_idx)) {
        fprintf(stderr, "FAIL: missing .gnu.linkonce.this_module section\n");
        return 1;
    }

    const Elf64_Shdr *sh = &mod->shdrs[mod_idx];
    if (sh->sh_type != SHT_PROGBITS || !file_section_bounds_ok(mod, sh) || sh->sh_size == 0) {
        fprintf(stderr, "FAIL: .gnu.linkonce.this_module must be non-empty SHT_PROGBITS in file bounds\n");
        return 1;
    }
    if ((sh->sh_flags & (SHF_WRITE | SHF_ALLOC)) != (SHF_WRITE | SHF_ALLOC)) {
        fprintf(stderr, "FAIL: .gnu.linkonce.this_module missing SHF_WRITE|SHF_ALLOC (flags=0x%llx)\n",
                (unsigned long long)sh->sh_flags);
        errs++;
    }

    int has_this_mod_sym = 0;
    int has_init_sym = 0;
    int has_exit_sym = 0;
    for (size_t i = 1; i < mod->sym_cnt; i++) {
        const Elf64_Sym *s = &mod->syms[i];
        const char *name = sym_name(mod, s);
        if (strcmp(name, "__this_module") == 0 && s->st_shndx == mod_idx) {
            has_this_mod_sym = 1;
        } else if ((strcmp(name, "init_module") == 0 ||
                    strcmp(name, "init_module.cfi_jt") == 0) &&
                   s->st_shndx != SHN_UNDEF) {
            has_init_sym = 1;
        } else if ((strcmp(name, "cleanup_module") == 0 ||
                    strcmp(name, "cleanup_module.cfi_jt") == 0) &&
                   s->st_shndx != SHN_UNDEF) {
            has_exit_sym = 1;
        }
    }

    if (!has_this_mod_sym) {
        fprintf(stderr, "FAIL: __this_module symbol not defined in .gnu.linkonce.this_module\n");
        errs++;
    }
    if (!has_init_sym) {
        fprintf(stderr, "FAIL: init_module symbol missing or undefined\n");
        errs++;
    }
    if (!has_exit_sym) {
        fprintf(stderr, "FAIL: cleanup_module symbol missing or undefined\n");
        errs++;
    }

    int rela_init = 0, rela_exit = 0;
    size_t exec_relas = 0;
    for (uint32_t i = 0; i < mod->shnum; i++) {
        const Elf64_Shdr *rsh = &mod->shdrs[i];
        if (rsh->sh_type != SHT_RELA || rsh->sh_info != mod_idx) continue;
        if (!file_section_bounds_ok(mod, rsh) || rsh->sh_entsize != sizeof(Elf64_Rela)) {
            fprintf(stderr, "FAIL: malformed RELA section for .gnu.linkonce.this_module\n");
            errs++;
            continue;
        }
        const Elf64_Rela *relas = (const Elf64_Rela *)(mod->base + rsh->sh_offset);
        size_t rcnt = (size_t)(rsh->sh_size / sizeof(Elf64_Rela));
        for (size_t r = 0; r < rcnt; r++) {
            uint32_t sidx = (uint32_t)ELF64_R_SYM(relas[r].r_info);
            if (sidx >= mod->sym_cnt) continue;
            const Elf64_Sym *rsym = &mod->syms[sidx];
            const char *sname = sym_name(mod, rsym);
            const char *secname = (rsym->st_shndx < mod->shnum)
                                ? section_name(mod, rsym->st_shndx) : "";
            if (rsym->st_shndx < mod->shnum &&
                (mod->shdrs[rsym->st_shndx].sh_flags & SHF_EXECINSTR)) {
                exec_relas++;
            }
            if (strcmp(sname, "init_module") == 0 ||
                strcmp(sname, "init_module.cfi_jt") == 0 ||
                strcmp(sname, "khush_lkm_init") == 0 ||
                (ELF64_ST_TYPE(rsym->st_info) == STT_SECTION &&
                 strcmp(secname, ".init.text") == 0)) {
                rela_init = 1;
            }
            if (strcmp(sname, "cleanup_module") == 0 ||
                strcmp(sname, "cleanup_module.cfi_jt") == 0 ||
                strcmp(sname, "khush_lkm_exit") == 0 ||
                (ELF64_ST_TYPE(rsym->st_info) == STT_SECTION &&
                 strcmp(secname, ".exit.text") == 0)) {
                rela_exit = 1;
            }
        }
    }
    if ((!rela_init || !rela_exit) && exec_relas < 2) {
        fprintf(stderr, "FAIL: .gnu.linkonce.this_module relocations missing init=%d exit=%d\n",
                rela_init, rela_exit);
        errs++;
    }

    if (errs == 0) {
        printf("[OK] .gnu.linkonce.this_module size=0x%llx (__this_module + init_module + cleanup_module)\n",
               (unsigned long long)sh->sh_size);
    }
    return errs;
}

static int check_modinfo_section(const struct elf_view *mod)
{
    uint32_t mi_idx = 0;
    if (!find_section(mod, ".modinfo", &mi_idx)) {
        fprintf(stderr, "FAIL: missing .modinfo section\n");
        return 1;
    }

    const Elf64_Shdr *sh = &mod->shdrs[mi_idx];
    if (sh->sh_type != SHT_PROGBITS || (sh->sh_flags & SHF_ALLOC) == 0 ||
        !file_section_bounds_ok(mod, sh) || sh->sh_size == 0) {
        fprintf(stderr, "FAIL: .modinfo must be non-empty SHF_ALLOC SHT_PROGBITS in file bounds\n");
        return 1;
    }

    const char *data = (const char *)(mod->base + sh->sh_offset);
    size_t len = (size_t)sh->sh_size;

    const char *license = NULL;
    const char *name = NULL;
    const char *vermagic = NULL;

    size_t pos = 0;
    while (pos < len) {
        while (pos < len && data[pos] == '\0') pos++;
        if (pos >= len) break;
        size_t start = pos;
        while (pos < len && data[pos] != '\0') pos++;
        if (pos == len) {
            fprintf(stderr, "FAIL: .modinfo entry not NUL-terminated\n");
            return 1;
        }
        const char *entry = data + start;
        if (strncmp(entry, "license=", 8) == 0 && entry[8] != '\0') license = entry + 8;
        else if (strncmp(entry, "name=", 5) == 0 && entry[5] != '\0') name = entry + 5;
        else if (strncmp(entry, "vermagic=", 9) == 0 && entry[9] != '\0') vermagic = entry + 9;
    }

    int errs = 0;
    if (!license_is_gpl_compatible(license)) {
        fprintf(stderr, "FAIL: .modinfo missing GPL-compatible license= (got '%s')\n",
                license ? license : "<none>");
        errs++;
    }
    if (!name) {
        fprintf(stderr, "FAIL: .modinfo missing name=\n");
        errs++;
    }
    if (!vermagic) {
        fprintf(stderr, "FAIL: .modinfo missing vermagic=\n");
        errs++;
    }

    if (errs == 0) {
        printf("[OK] .modinfo name=%s license=%s vermagic=\"%s\"\n", name, license, vermagic);
    }
    return errs;
}

static int check_arm64_plt_sections(const struct elf_view *mod)
{
    int errs = 0;
    if (!find_section(mod, ".plt", NULL)) {
        fprintf(stderr, "FAIL: missing .plt section (required by arm64 module loader)\n");
        errs++;
    }
    if (!find_section(mod, ".init.plt", NULL)) {
        fprintf(stderr, "FAIL: missing .init.plt section (required by arm64 module loader)\n");
        errs++;
    }
    if (errs == 0) {
        printf("[OK] .plt and .init.plt sections present\n");
    }
    return errs;
}

static int check_undefined_symbols(const struct elf_view *mod, const struct vml_sym_table *vml)
{
    int errs = 0;
    size_t undef_cnt = 0;

    for (size_t i = 1; i < mod->sym_cnt; i++) {
        const Elf64_Sym *s = &mod->syms[i];
        const char *name = sym_name(mod, s);

        if (s->st_shndx == SHN_COMMON) {
            fprintf(stderr, "FAIL: SHN_COMMON symbol '%s' (compile with -fno-common)\n", name);
            errs++;
            continue;
        }
        if (s->st_shndx != SHN_UNDEF) continue;
        if (!name[0]) continue;

        undef_cnt++;
        const struct vml_sym_entry *e = lookup_vmlinux_sym(vml, name);
        if (!e) {
            fprintf(stderr, "FAIL: unresolved SHN_UNDEF symbol '%s' not defined as STB_GLOBAL/STB_WEAK in vmlinux\n",
                    name);
            errs++;
        } else {
            printf("  [SYM] %-32s -> 0x%016llx (%s)\n",
                   name, (unsigned long long)e->value,
                   e->bind == STB_GLOBAL ? "GLOBAL" : "WEAK");
        }
    }

    if (undef_cnt == 0) {
        fprintf(stderr, "FAIL: module has zero SHN_UNDEF symbols (unexpected)\n");
        errs++;
    } else if (errs == 0) {
        printf("[OK] all %zu SHN_UNDEF symbols resolved in vmlinux (%zu global/weak vmlinux symbols indexed)\n",
               undef_cnt, vml->count);
    }
    return errs;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s <module.ko> <vmlinux>\n", argv[0]);
        return 2;
    }

    struct elf_view mod, vml;
    if (elf_open(argv[1], 1, &mod) != 0) return 2;
    if (elf_open(argv[2], 0, &vml) != 0) {
        elf_close(&mod);
        return 2;
    }

    struct vml_sym_table vtbl;
    if (build_vmlinux_table(&vml, &vtbl) != 0) {
        elf_close(&mod);
        elf_close(&vml);
        return 2;
    }

    printf("check_symbol: module=%s vmlinux=%s\n", argv[1], argv[2]);

    int errs = 0;
    errs += check_versions_sections(&mod);
    errs += check_this_module_section(&mod);
    errs += check_modinfo_section(&mod);
    errs += check_arm64_plt_sections(&mod);
    errs += check_undefined_symbols(&mod, &vtbl);

    free(vtbl.slots);
    elf_close(&mod);
    elf_close(&vml);

    if (errs != 0) {
        fprintf(stderr, "FAIL: %d check(s) failed for %s\n", errs, argv[1]);
        return 1;
    }

    printf("PASS: %s verified against %s\n", argv[1], argv[2]);
    return 0;
}
