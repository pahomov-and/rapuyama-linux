// read-only debugfs view of the E72's (RM-530, fw 091.004) preserved ISASW memory for the
// cellular port: /sys/kernel/debug/e72mem/<phys>. The E5 module (e5mem) with the E72 layout:
// everything above 0x18000000 on the E5 sits 0x08000000 lower, the code is 0x3bb000 long, the
// SIM patch window and the SBIF RAM drives moved (page tables of dump1). Nothing is written.
#include <linux/module.h>
#include <linux/debugfs.h>
#include <linux/io.h>
#include <linux/of.h>

static const struct { phys_addr_t base; size_t size; } reg[] = {
	{ 0x10480000, 0x3bb000 },	/* ISASW code (V c6300000) */
	{ 0x100db000, 0x2000 },		/* SIM patch window (V c60f0000) */
	{ 0x17b60000, 0x180000 },	/* symbian top, DSP pool 2 at 0x17c90000 (V cb580000) */
	{ 0x17d50000, 0x280000 },	/* ISASW data (V c6800000) */
	{ 0x17fe0000, 0x10000 },	/* secure message pool (V c6b00000) */
	/* everything below Linux RAM (page tables, DSP areas, SBIF RAM drives at 0x11300000), 2 MB each */
	{ 0x10000000, 0x200000 }, { 0x10200000, 0x200000 }, { 0x10400000, 0x200000 },
	{ 0x10600000, 0x200000 }, { 0x10800000, 0x200000 }, { 0x10a00000, 0x200000 },
	{ 0x10c00000, 0x200000 }, { 0x10e00000, 0x200000 }, { 0x11000000, 0x200000 },
	{ 0x11200000, 0x200000 }, { 0x11400000, 0x200000 },
};
static void *virt[ARRAY_SIZE(reg)];
static struct debugfs_blob_wrapper blob[ARRAY_SIZE(reg)];
static struct dentry *dir;
/* e72-linux: the DSP's second buffer pool (V cb580000, pa 0x17c90000, 320 KB) uncached, for the
 * runtime's refresh of what the DSP wrote there (GSM/GPRS: the firmware invalidates ranges in it;
 * the cached view above can return stale lines) */
#define POOL2_PA 0x17c90000
#define POOL2_SIZE 0x50000
static void *pool2;
static struct debugfs_blob_wrapper pool2_blob;

static int __init e72mem_init(void)
{
	unsigned int i;
	char name[16];

	if (!of_machine_is_compatible("nokia,e72"))
		return -ENODEV;
	dir = debugfs_create_dir("e72mem", NULL);
	for (i = 0; i < ARRAY_SIZE(reg); i++) {
		virt[i] = memremap(reg[i].base, reg[i].size, MEMREMAP_WB);
		if (!virt[i]) {
			pr_warn("e72mem: %pa not mapped\n", &reg[i].base);
			continue;
		}
		blob[i].data = virt[i];
		blob[i].size = reg[i].size;
		snprintf(name, sizeof(name), "%08x", (u32)reg[i].base);
		debugfs_create_blob(name, 0400, dir, &blob[i]);
	}
	pool2 = memremap(POOL2_PA, POOL2_SIZE, MEMREMAP_WC);
	if (pool2) {
		pool2_blob.data = pool2;
		pool2_blob.size = POOL2_SIZE;
		debugfs_create_blob("pool2", 0400, dir, &pool2_blob);
	}
	return 0;
}

static void __exit e72mem_exit(void)
{
	unsigned int i;

	debugfs_remove_recursive(dir);
	if (pool2)
		memunmap(pool2);
	for (i = 0; i < ARRAY_SIZE(reg); i++)
		if (virt[i])
			memunmap(virt[i]);
}

module_init(e72mem_init);
module_exit(e72mem_exit);
MODULE_LICENSE("GPL");
