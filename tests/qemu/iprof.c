/* iprof.c - QEMU TCG plugin for the tests: guest instructions per 256-byte
   code block while the file /tmp/prof_on exists, written to /tmp/iprof.txt
   when QEMU exits. With -icount shift=0 this is where the guest's (virtual)
   time goes. Build:
     gcc -shared -fPIC -O2 -o libiprof.so iprof.c -I<qemu>/include/qemu $(pkg-config --cflags glib-2.0)
   Use: qemu-system-x86_64 -plugin ./libiprof.so ...

   Copyright (c) 2026 ages2001
   License: the license of the driver it is part of (LICENSE in the repository root) */
#include <glib.h>
#include <stdio.h>
#include <sys/stat.h>
#include <qemu-plugin.h>
QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;
typedef struct { uint64_t pc; uint64_t n; } TBI;
static GHashTable *h; static uint64_t calls, on, total;
static void exec_cb(unsigned int cpu, void *ud)
{
    TBI *t = ud;
    if ((++calls & 0xFFFFF) == 0) { struct stat st; on = stat("/tmp/prof_on", &st) == 0; }
    if (!on) return;
    uint64_t key = t->pc >> 8;
    uint64_t *v = g_hash_table_lookup(h, &key);
    if (!v) { uint64_t *k = g_new(uint64_t, 1); *k = key; v = g_new0(uint64_t, 1); g_hash_table_insert(h, k, v); }
    *v += t->n; total += t->n;
}
static void tb_trans(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    TBI *t = g_new(TBI, 1);
    t->pc = qemu_plugin_tb_vaddr(tb); t->n = qemu_plugin_tb_n_insns(tb);
    qemu_plugin_register_vcpu_tb_exec_cb(tb, exec_cb, QEMU_PLUGIN_CB_NO_REGS, t);
}
static void dump(qemu_plugin_id_t id, void *p)
{
    FILE *f = fopen("/tmp/iprof.txt", "w"); GHashTableIter it; gpointer k, v;
    fprintf(f, "total %llu\n", (unsigned long long)total);
    g_hash_table_iter_init(&it, h);
    while (g_hash_table_iter_next(&it, &k, &v)) fprintf(f, "%016llx %llu\n", (unsigned long long)(*(uint64_t *)k << 8), (unsigned long long)*(uint64_t *)v);
    fclose(f);
}
QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv)
{
    h = g_hash_table_new(g_int64_hash, g_int64_equal);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans);
    qemu_plugin_register_atexit_cb(id, dump, NULL);
    return 0;
}
