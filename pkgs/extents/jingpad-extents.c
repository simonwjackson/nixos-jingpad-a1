/* The root of NixOS: an ext4 image in a file on Android's f2fs. Linux writes the
 * blocks of the storage that hold the file, through a device-mapper linear table,
 * and not through f2fs. So it writes no f2fs metadata (superblock, checkpoint, SIT,
 * NAT, SSA, node blocks). See docs/storage.md.
 *
 * The file must be pinned (F2FS_IOC_SET_PIN_FILE: no cleaning moves it and every
 * rewrite is in place) and fully written once, so that every block has a fixed
 * physical address. The installation records these in a manifest ("seal"). Each
 * start reads the extents again with FIEMAP from a read-only f2fs mount and maps
 * only if they are identical.
 *
 *   jingpad-extents info DEV                 f2fs superblock and current checkpoint
 *                                       of DEV (read-only)
 *   jingpad-extents meta-hash DEV            FNV-1a 64 of everything before the f2fs
 *                                       main area (superblocks, checkpoints,
 *                                       SIT, NAT, SSA), read with O_DIRECT so
 *                                       that no page cache hides a write
 *   jingpad-extents pin FILE                 pin FILE (f2fs, read-write mount only)
 *   jingpad-extents pin-status FILE          pinned? and the GC failure count
 *   jingpad-extents seal FILE                print the manifest of FILE
 *   jingpad-extents check FILE MANIFEST      FILE's extents equal the manifest
 *   jingpad-extents table DEV FILE MANIFEST  check, then print the dm table
 *   jingpad-extents map NAME DEV FILE MANIFEST
 *                                       check, then create /dev/dm-N, a linear
 *                                       map of DEV's blocks of FILE; prints
 *                                       the node path
 *   jingpad-extents unmap NAME               remove the dm device NAME
 *
 * Every check refuses rather than guesses: the file must be a regular,
 * unencrypted, uncompressed, pinned file on f2fs, a whole number of 4 KiB
 * blocks, with every extent mapped (no hole, no unwritten or delayed
 * extent), no physical overlap, and every extent inside the main area of the
 * f2fs on DEV. For map and table the f2fs that holds FILE must be the one on
 * DEV: the first 4 KiB of both devices are compared.
 *
 * Exit status: 0 ok, 1 refused or failed, 2 usage.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>
#include <linux/dm-ioctl.h>
#include <linux/fiemap.h>
#include <linux/fs.h>

#define F2FS_SUPER_MAGIC 0xF2F52010u
#define F2FS_IOCTL_MAGIC 0xf5
#define F2FS_IOC_SET_PIN_FILE _IOW(F2FS_IOCTL_MAGIC, 13, uint32_t)
#define F2FS_IOC_GET_PIN_FILE _IOR(F2FS_IOCTL_MAGIC, 14, uint32_t)
#define BLK 4096u
#define MANIFEST_MAGIC "jingpad-extents 1"

static void die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fputs("jingpad-extents: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	exit(1);
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }

/* f2fs-tools f2fs_cal_crc32 and the kernel's f2fs_crc32: crc32_le seeded
 * with the magic, no final inversion. */
static uint32_t f2fs_crc32(const uint8_t *p, size_t len)
{
	uint32_t crc = F2FS_SUPER_MAGIC;
	while (len--) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++)
			crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
	}
	return crc;
}

static void read_at(int fd, void *buf, size_t len, uint64_t off, const char *what)
{
	ssize_t n = pread(fd, buf, len, (off_t)off);
	if (n != (ssize_t)len)
		die("read %s at %" PRIu64 ": %s", what, off, n < 0 ? strerror(errno) : "short read");
}

/* Superblock fields, offsets from the start of struct f2fs_super_block
 * (include/linux/f2fs_fs.h, the same in 4.14 and 7.3 up to `feature`). */
struct sb {
	uint16_t major, minor;
	uint32_t log_blocksize, log_blocks_per_seg, checksum_offset;
	uint64_t block_count;
	uint32_t segment_count, segment_count_main, segment0_blkaddr, cp_blkaddr, main_blkaddr;
	uint8_t uuid[16];
	char version[257], init_version[257];
	uint32_t feature;
	int crc_ok; /* -1: no SB_CHKSUM feature */
};

static void parse_sb(int fd, struct sb *s)
{
	uint8_t b[BLK];
	read_at(fd, b, sizeof b, 0, "superblock");
	const uint8_t *r = b + 1024;
	if (le32(r) != F2FS_SUPER_MAGIC)
		die("no f2fs superblock (magic 0x%08x)", le32(r));
	s->major = le16(r + 4);
	s->minor = le16(r + 6);
	s->log_blocksize = le32(r + 16);
	s->log_blocks_per_seg = le32(r + 20);
	s->checksum_offset = le32(r + 32);
	s->block_count = le64(r + 36);
	s->segment_count = le32(r + 48);
	s->segment_count_main = le32(r + 68);
	s->segment0_blkaddr = le32(r + 72);
	s->cp_blkaddr = le32(r + 76);
	s->main_blkaddr = le32(r + 92);
	memcpy(s->uuid, r + 108, 16);
	memcpy(s->version, r + 1668, 256);
	s->version[256] = 0;
	memcpy(s->init_version, r + 1924, 256);
	s->init_version[256] = 0;
	s->feature = le32(r + 2180);
	if (s->log_blocksize != 12)
		die("f2fs block size 2^%u, not 4096", s->log_blocksize);
	if (s->log_blocks_per_seg < 1 || s->log_blocks_per_seg > 16)
		die("f2fs log_blocks_per_seg %u", s->log_blocks_per_seg);
	if (s->cp_blkaddr < s->segment0_blkaddr || s->main_blkaddr <= s->cp_blkaddr ||
	    s->main_blkaddr + ((uint64_t)s->segment_count_main << s->log_blocks_per_seg) > s->block_count)
		die("f2fs layout does not add up (segment0 %u, cp %u, main %u, main segments %u, blocks %" PRIu64 ")",
		    s->segment0_blkaddr, s->cp_blkaddr, s->main_blkaddr, s->segment_count_main, s->block_count);
	s->crc_ok = -1;
	if (s->feature & 0x0800) {
		if (s->checksum_offset < 8 || s->checksum_offset > 3072 - 4)
			die("superblock checksum_offset %u", s->checksum_offset);
		s->crc_ok = f2fs_crc32(r, s->checksum_offset) == le32(r + s->checksum_offset);
	}
}

static const char *const feature_names[32] = {
	"encrypt", "blkzoned", "atomic_write", "extra_attr", "project_quota",
	"inode_checksum", "flexible_inline_xattr", "quota_ino", "inode_crtime",
	"lost_found", "verity", "sb_checksum", "casefold", "compression", "ro",
	"device_alias", "packed_ssa",
};

static const char *const cp_flag_names[32] = {
	"umount", "orphan_present", "compact_sum", "error", "fsck", "fastboot",
	"crc_recovery", "nat_bits", "trimmed", "nocrc_recovery",
	"large_nat_bitmap", "quota_need_fsck", "disabled", "disabled_quick",
	"resizefs",
};

static void print_bits(uint32_t v, const char *const names[32])
{
	for (int i = 0; i < 32; i++)
		if (v & (1u << i)) {
			if (names[i])
				printf(" %s", names[i]);
			else
				printf(" bit%d", i);
		}
	putchar('\n');
}

struct cp {
	int ok;
	uint64_t version;
	uint32_t flags;
};

static void read_cp(int fd, uint64_t blkaddr, struct cp *c)
{
	uint8_t b[BLK], t[BLK];
	c->ok = 0;
	read_at(fd, b, sizeof b, blkaddr * BLK, "checkpoint");
	uint32_t off = le32(b + 164);
	if (off < 192 || off > BLK - 4 || f2fs_crc32(b, off) != le32(b + off))
		return;
	c->version = le64(b);
	c->flags = le32(b + 132);
	uint32_t total = le32(b + 136);
	if (total < 2 || total > 4096)
		return;
	read_at(fd, t, sizeof t, (blkaddr + total - 1) * BLK, "checkpoint tail");
	uint32_t toff = le32(t + 164);
	if (toff < 192 || toff > BLK - 4 || f2fs_crc32(t, toff) != le32(t + toff) || le64(t) != c->version)
		return;
	c->ok = 1;
}

static int cmd_info(const char *dev)
{
	int fd = open(dev, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		die("open %s: %s", dev, strerror(errno));
	struct sb s;
	parse_sb(fd, &s);
	printf("f2fs %u.%u\n", s.major, s.minor);
	printf("version %s\ninit_version %s\n", s.version, s.init_version);
	printf("uuid ");
	for (int i = 0; i < 16; i++)
		printf("%02x", s.uuid[i]);
	printf("\nfeatures 0x%08x", s.feature);
	print_bits(s.feature, feature_names);
	printf("superblock crc %s\n", s.crc_ok < 0 ? "absent" : s.crc_ok ? "ok" : "BAD");
	printf("block_count %" PRIu64 "\nsegment0_blkaddr %u\ncp_blkaddr %u\nmain_blkaddr %u\nsegment_count_main %u\nlog_blocks_per_seg %u\n",
	       s.block_count, s.segment0_blkaddr, s.cp_blkaddr, s.main_blkaddr, s.segment_count_main, s.log_blocks_per_seg);
	struct cp c[2];
	for (int i = 0; i < 2; i++) {
		read_cp(fd, s.cp_blkaddr + ((uint64_t)i << s.log_blocks_per_seg), &c[i]);
		if (c[i].ok) {
			printf("cp%d version %" PRIu64 " (0x%" PRIx64 ") flags 0x%08x", i + 1, c[i].version, c[i].version, c[i].flags);
			print_bits(c[i].flags, cp_flag_names);
		} else {
			printf("cp%d invalid\n", i + 1);
		}
	}
	int cur = c[0].ok && (!c[1].ok || c[0].version >= c[1].version) ? 0 : c[1].ok ? 1 : -1;
	if (cur < 0)
		die("no valid checkpoint");
	printf("current cp%d version %" PRIu64 " (0x%" PRIx64 ") flags 0x%08x", cur + 1, c[cur].version, c[cur].version, c[cur].flags);
	print_bits(c[cur].flags, cp_flag_names);
	return 0;
}

static int cmd_meta_hash(const char *dev)
{
	int fd = open(dev, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		die("open %s: %s", dev, strerror(errno));
	struct sb s;
	parse_sb(fd, &s);
	close(fd);
	fd = open(dev, O_RDONLY | O_CLOEXEC | O_DIRECT);
	if (fd < 0)
		die("open %s O_DIRECT: %s", dev, strerror(errno));
	const size_t chunk = 1 << 20;
	uint8_t *buf;
	if (posix_memalign((void **)&buf, BLK, chunk))
		die("out of memory");
	uint64_t h = 0xcbf29ce484222325ull, end = (uint64_t)s.main_blkaddr * BLK;
	for (uint64_t at = 0; at < end; at += chunk) {
		size_t len = end - at < chunk ? (size_t)(end - at) : chunk;
		read_at(fd, buf, len, at, "metadata");
		for (size_t i = 0; i < len; i++)
			h = (h ^ buf[i]) * 0x100000001b3ull;
	}
	printf("fnv64 %016" PRIx64 " blocks %u\n", h, s.main_blkaddr);
	return 0;
}

struct ext {
	uint64_t logical, physical, length;
};

struct map {
	uint64_t size;
	size_t n, cap;
	struct ext *e;
};

static void push(struct map *m, uint64_t l, uint64_t p, uint64_t len)
{
	if (m->n && m->e[m->n - 1].logical + m->e[m->n - 1].length == l &&
	    m->e[m->n - 1].physical + m->e[m->n - 1].length == p) {
		m->e[m->n - 1].length += len;
		return;
	}
	if (m->n == m->cap) {
		m->cap = m->cap ? m->cap * 2 : 256;
		m->e = realloc(m->e, m->cap * sizeof *m->e);
		if (!m->e)
			die("out of memory");
	}
	m->e[m->n++] = (struct ext){ l, p, len };
}

static int by_physical(const void *a, const void *b)
{
	const struct ext *x = a, *y = b;
	return x->physical < y->physical ? -1 : x->physical > y->physical;
}

/* Coverage, alignment and physical overlap of a normalised map. */
static void validate(const struct map *m, const char *what)
{
	uint64_t at = 0;
	if (!m->n || !m->size || m->size % BLK)
		die("%s: size %" PRIu64 " is not a whole number of 4 KiB blocks", what, m->size);
	for (size_t i = 0; i < m->n; i++) {
		const struct ext *e = &m->e[i];
		if (e->logical % BLK || e->physical % BLK || e->length % BLK || !e->length)
			die("%s: extent %zu not 4 KiB aligned", what, i);
		if (e->logical != at)
			die("%s: hole at %" PRIu64, what, at);
		at += e->length;
	}
	if (at != m->size)
		die("%s: extents end at %" PRIu64 ", size %" PRIu64, what, at, m->size);
	struct ext *s = malloc(m->n * sizeof *s);
	if (!s)
		die("out of memory");
	memcpy(s, m->e, m->n * sizeof *s);
	qsort(s, m->n, sizeof *s, by_physical);
	for (size_t i = 1; i < m->n; i++)
		if (s[i - 1].physical + s[i - 1].length > s[i].physical)
			die("%s: extents overlap at physical %" PRIu64, what, s[i].physical);
	free(s);
}

/* Read FILE's extents. Refuses anything that is not a pinned, fully
 * allocated, plain f2fs file. Returns the open descriptor. */
static int file_map(const char *path, struct map *m)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		die("open %s: %s", path, strerror(errno));
	struct stat st;
	struct statfs sf;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode))
		die("%s: not a regular file", path);
	if (fstatfs(fd, &sf) || (uint32_t)sf.f_type != F2FS_SUPER_MAGIC)
		die("%s: not on f2fs", path);
	int fl = 0;
	if (ioctl(fd, FS_IOC_GETFLAGS, &fl))
		die("%s: FS_IOC_GETFLAGS: %s", path, strerror(errno));
	if (!(fl & FS_NOCOW_FL))
		die("%s: not pinned (no FS_NOCOW_FL)", path);
	if (fl & (FS_ENCRYPT_FL | FS_COMPR_FL | FS_INLINE_DATA_FL))
		die("%s: encrypted, compressed or inline (flags 0x%x)", path, fl);
	m->size = (uint64_t)st.st_size;
	const unsigned batch = 512;
	struct fiemap *fm = calloc(1, sizeof *fm + batch * sizeof(struct fiemap_extent));
	if (!fm)
		die("out of memory");
	uint64_t start = 0;
	int last = 0;
	while (!last && start < m->size) {
		memset(fm, 0, sizeof *fm);
		fm->fm_start = start;
		fm->fm_length = m->size - start;
		fm->fm_flags = FIEMAP_FLAG_SYNC;
		fm->fm_extent_count = batch;
		if (ioctl(fd, FS_IOC_FIEMAP, fm))
			die("%s: FIEMAP: %s", path, strerror(errno));
		if (!fm->fm_mapped_extents)
			break;
		uint64_t was = start;
		for (unsigned i = 0; i < fm->fm_mapped_extents; i++) {
			struct fiemap_extent *x = &fm->fm_extents[i];
			uint32_t bad = x->fe_flags & ~(uint32_t)(FIEMAP_EXTENT_LAST | FIEMAP_EXTENT_MERGED);
			if (bad)
				die("%s: extent at %llu has flags 0x%x (unwritten, delayed, encoded or similar)",
				    path, (unsigned long long)x->fe_logical, x->fe_flags);
			uint64_t l = x->fe_logical, p = x->fe_physical, len = x->fe_length;
			if (l < start) { /* an extent may start before the requested range */
				uint64_t cut = start - l;
				if (cut >= len)
					continue;
				l += cut; p += cut; len -= cut;
			}
			if (l + len > m->size)
				len = m->size - l;
			push(m, l, p, len);
			start = l + len;
			if (x->fe_flags & FIEMAP_EXTENT_LAST)
				last = 1;
		}
		if (!last && start == was)
			die("%s: FIEMAP made no progress at %" PRIu64, path, start);
	}
	free(fm);
	validate(m, path);
	return fd;
}

static void print_manifest(FILE *f, const struct map *m)
{
	fprintf(f, "%s\nsize %" PRIu64 "\nextents %zu\n", MANIFEST_MAGIC, m->size, m->n);
	for (size_t i = 0; i < m->n; i++)
		fprintf(f, "%" PRIu64 " %" PRIu64 " %" PRIu64 "\n", m->e[i].logical, m->e[i].physical, m->e[i].length);
}

static void read_manifest(const char *path, struct map *m)
{
	FILE *f = fopen(path, "re");
	if (!f)
		die("open %s: %s", path, strerror(errno));
	char line[256];
	size_t n = 0;
	if (!fgets(line, sizeof line, f) || strcmp(line, MANIFEST_MAGIC "\n"))
		die("%s: not a jingpad-extents manifest", path);
	if (fscanf(f, "size %" SCNu64 "\nextents %zu\n", &m->size, &n) != 2)
		die("%s: bad header", path);
	for (size_t i = 0; i < n; i++) {
		uint64_t l, p, len;
		if (fscanf(f, "%" SCNu64 " %" SCNu64 " %" SCNu64 "\n", &l, &p, &len) != 3)
			die("%s: bad extent line %zu", path, i);
		size_t before = m->n;
		push(m, l, p, len);
		if (m->n == before)
			die("%s: extent %zu is not normalised", path, i);
	}
	if (m->n != n || fgetc(f) != EOF)
		die("%s: extent count does not match", path);
	fclose(f);
	validate(m, path);
}

static void same(const struct map *a, const struct map *b)
{
	if (a->size != b->size)
		die("size changed: file %" PRIu64 ", manifest %" PRIu64, a->size, b->size);
	if (a->n != b->n)
		die("extent count changed: file %zu, manifest %zu", a->n, b->n);
	for (size_t i = 0; i < a->n; i++)
		if (memcmp(&a->e[i], &b->e[i], sizeof a->e[i]))
			die("extent %zu changed", i);
}

/* The f2fs holding FILE (st_dev) must be the f2fs on DEV, and every extent
 * must lie inside DEV's f2fs main area. */
static void check_device(int filefd, const char *dev, const struct map *m, dev_t *rdev)
{
	int dfd = open(dev, O_RDONLY | O_CLOEXEC);
	if (dfd < 0)
		die("open %s: %s", dev, strerror(errno));
	struct stat ds, fs;
	if (fstat(dfd, &ds) || !S_ISBLK(ds.st_mode))
		die("%s: not a block device", dev);
	*rdev = ds.st_rdev;
	uint64_t dev_bytes = 0;
	if (ioctl(dfd, BLKGETSIZE64, &dev_bytes))
		die("%s: BLKGETSIZE64: %s", dev, strerror(errno));
	struct sb s;
	parse_sb(dfd, &s);
	if (s.crc_ok == 0)
		die("%s: superblock checksum bad", dev);
	uint64_t main0 = (uint64_t)s.main_blkaddr * BLK;
	uint64_t main1 = main0 + ((uint64_t)s.segment_count_main << s.log_blocks_per_seg) * BLK;
	if (main1 > dev_bytes || main1 > s.block_count * BLK)
		die("%s: main area ends at %" PRIu64 ", past the device", dev, main1);
	for (size_t i = 0; i < m->n; i++)
		if (m->e[i].physical < main0 || m->e[i].physical + m->e[i].length > main1)
			die("extent %zu (%" PRIu64 "+%" PRIu64 ") is outside the f2fs main area [%" PRIu64 ",%" PRIu64 ")",
			    i, m->e[i].physical, m->e[i].length, main0, main1);
	if (fstat(filefd, &fs))
		die("fstat: %s", strerror(errno));
	char p[160], name[128] = "";
	snprintf(p, sizeof p, "/sys/dev/block/%u:%u/uevent", major(fs.st_dev), minor(fs.st_dev));
	FILE *u = fopen(p, "re");
	if (!u)
		die("%s: %s", p, strerror(errno));
	char line[128];
	while (fgets(line, sizeof line, u))
		if (!strncmp(line, "DEVNAME=", 8)) {
			line[strcspn(line, "\n")] = 0;
			snprintf(name, sizeof name, "%s", line + 8);
		}
	fclose(u);
	if (!*name)
		die("%s: no DEVNAME", p);
	snprintf(p, sizeof p, "/dev/%s", name);
	int hfd = open(p, O_RDONLY | O_CLOEXEC);
	if (hfd < 0)
		die("open %s: %s", p, strerror(errno));
	uint8_t a[BLK], b[BLK];
	read_at(dfd, a, BLK, 0, dev);
	read_at(hfd, b, BLK, 0, p);
	if (memcmp(a, b, BLK))
		die("the f2fs holding the file (%s) is not the one on %s", p, dev);
	close(hfd);
	close(dfd);
}

static void dm_init(struct dm_ioctl *d, size_t size, const char *name)
{
	memset(d, 0, size);
	d->version[0] = DM_VERSION_MAJOR;
	d->version[1] = 0;
	d->version[2] = 0;
	d->data_size = (uint32_t)size;
	d->data_start = sizeof *d;
	if (strlen(name) >= DM_NAME_LEN)
		die("dm name too long");
	snprintf(d->name, DM_NAME_LEN, "%s", name);
}

static int dm_control(void)
{
	int fd = open("/dev/mapper/control", O_RDWR | O_CLOEXEC);
	if (fd < 0)
		die("open /dev/mapper/control: %s (kernel without CONFIG_BLK_DEV_DM?)", strerror(errno));
	return fd;
}

static void dm_remove(int c, const char *name)
{
	struct dm_ioctl d;
	dm_init(&d, sizeof d, name);
	if (ioctl(c, DM_DEV_REMOVE, &d))
		fprintf(stderr, "jingpad-extents: remove %s: %s\n", name, strerror(errno));
}

static size_t align8(size_t v) { return (v + 7) & ~(size_t)7; }

static int cmd_map(const char *name, const char *dev, const struct map *m, dev_t rdev)
{
	size_t size = align8(sizeof(struct dm_ioctl));
	for (size_t i = 0; i < m->n; i++)
		size += align8(sizeof(struct dm_target_spec) + 48);
	int c = dm_control();
	struct dm_ioctl d;
	dm_init(&d, sizeof d, name);
	if (ioctl(c, DM_DEV_CREATE, &d))
		die("create %s: %s", name, strerror(errno));
	uint8_t *buf = calloc(1, size);
	if (!buf) {
		dm_remove(c, name);
		die("out of memory");
	}
	struct dm_ioctl *t = (struct dm_ioctl *)buf;
	dm_init(t, size, name);
	t->data_start = (uint32_t)align8(sizeof *t);
	t->target_count = (uint32_t)m->n;
	size_t at = t->data_start;
	for (size_t i = 0; i < m->n; i++) {
		struct dm_target_spec *sp = (struct dm_target_spec *)(buf + at);
		sp->sector_start = m->e[i].logical / 512;
		sp->length = m->e[i].length / 512;
		snprintf(sp->target_type, DM_MAX_TYPE_NAME, "linear");
		char *params = (char *)(sp + 1);
		snprintf(params, 48, "%u:%u %" PRIu64, major(rdev), minor(rdev), m->e[i].physical / 512);
		size_t next = align8(sizeof *sp + strlen(params) + 1);
		sp->next = (uint32_t)next;
		at += next;
	}
	t->data_size = (uint32_t)at;
	if (ioctl(c, DM_TABLE_LOAD, buf)) {
		int e = errno;
		dm_remove(c, name);
		die("load table for %s on %s: %s", name, dev, strerror(e));
	}
	dm_init(&d, sizeof d, name);
	if (ioctl(c, DM_DEV_SUSPEND, &d)) { /* no DM_SUSPEND_FLAG: resume, i.e. activate */
		int e = errno;
		dm_remove(c, name);
		die("activate %s: %s", name, strerror(e));
	}
	printf("/dev/dm-%u\n", minor((dev_t)d.dev));
	free(buf);
	close(c);
	return 0;
}

static int usage(void)
{
	fputs("usage: jingpad-extents info DEV | meta-hash DEV | pin FILE | pin-status FILE | seal FILE |\n"
	      "       check FILE MANIFEST | table DEV FILE MANIFEST |\n"
	      "       map NAME DEV FILE MANIFEST | unmap NAME\n", stderr);
	return 2;
}

int main(int argc, char **argv)
{
	if (argc < 3)
		return usage();
	const char *cmd = argv[1];
	if (!strcmp(cmd, "info") && argc == 3)
		return cmd_info(argv[2]);
	if (!strcmp(cmd, "meta-hash") && argc == 3)
		return cmd_meta_hash(argv[2]);
	if (!strcmp(cmd, "pin") && argc == 3) {
		int fd = open(argv[2], O_RDWR | O_CLOEXEC | O_NOFOLLOW);
		uint32_t one = 1;
		if (fd < 0)
			die("open %s: %s", argv[2], strerror(errno));
		if (ioctl(fd, F2FS_IOC_SET_PIN_FILE, &one) < 0)
			die("%s: F2FS_IOC_SET_PIN_FILE: %s", argv[2], strerror(errno));
		return 0;
	}
	if (!strcmp(cmd, "pin-status") && argc == 3) {
		int fd = open(argv[2], O_RDONLY | O_CLOEXEC | O_NOFOLLOW), fl = 0;
		uint32_t failures = 0;
		if (fd < 0)
			die("open %s: %s", argv[2], strerror(errno));
		if (ioctl(fd, FS_IOC_GETFLAGS, &fl) || ioctl(fd, F2FS_IOC_GET_PIN_FILE, &failures))
			die("%s: %s", argv[2], strerror(errno));
		printf("pinned %s gc_failures %u\n", fl & FS_NOCOW_FL ? "yes" : "no", failures);
		return fl & FS_NOCOW_FL ? 0 : 1;
	}
	if (!strcmp(cmd, "seal") && argc == 3) {
		struct map m = { 0 };
		file_map(argv[2], &m);
		print_manifest(stdout, &m);
		return fflush(stdout) ? 1 : 0;
	}
	if (!strcmp(cmd, "check") && argc == 4) {
		struct map f = { 0 }, w = { 0 };
		file_map(argv[2], &f);
		read_manifest(argv[3], &w);
		same(&f, &w);
		printf("ok %zu extents, %" PRIu64 " bytes\n", f.n, f.size);
		return 0;
	}
	if ((!strcmp(cmd, "table") && argc == 5) || (!strcmp(cmd, "map") && argc == 6)) {
		int mapping = !strcmp(cmd, "map");
		const char *dev = argv[mapping ? 3 : 2], *file = argv[mapping ? 4 : 3], *man = argv[mapping ? 5 : 4];
		struct map f = { 0 }, w = { 0 };
		int fd = file_map(file, &f);
		read_manifest(man, &w);
		same(&f, &w);
		dev_t rdev;
		check_device(fd, dev, &f, &rdev);
		close(fd);
		if (mapping)
			return cmd_map(argv[2], dev, &f, rdev);
		for (size_t i = 0; i < f.n; i++)
			printf("%" PRIu64 " %" PRIu64 " linear %u:%u %" PRIu64 "\n", f.e[i].logical / 512,
			       f.e[i].length / 512, major(rdev), minor(rdev), f.e[i].physical / 512);
		return 0;
	}
	if (!strcmp(cmd, "unmap") && argc == 3) {
		int c = dm_control();
		struct dm_ioctl d;
		dm_init(&d, sizeof d, argv[2]);
		if (ioctl(c, DM_DEV_REMOVE, &d))
			die("remove %s: %s", argv[2], strerror(errno));
		return 0;
	}
	return usage();
}
