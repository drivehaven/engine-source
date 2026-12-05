/**
 * unix_io.c - Unix style disk io functions. Originated from the Linux-NTFS project.
 *
 * Copyright (c) 2000-2006 Anton Altaparmakov
 *
 * This program/include file is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as published
 * by the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program/include file is distributed in the hope that it will be
 * useful, but WITHOUT ANY WARRANTY; without even the implied warranty
 * of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program (in the main directory of the NTFS-3G
 * distribution in the file COPYING); if not, write to the Free Software
 * Foundation,Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif
#ifdef HAVE_STDLIB_H
#include <stdlib.h>
#endif
#ifdef HAVE_STRING_H
#include <string.h>
#endif
#ifdef HAVE_ERRNO_H
#include <errno.h>
#endif
#ifdef HAVE_STDIO_H
#include <stdio.h>
#endif
#ifdef HAVE_SYS_TYPES_H
#include <sys/types.h>
#endif
#ifdef HAVE_SYS_STAT_H
#include <sys/stat.h>
#endif
#ifdef HAVE_FCNTL_H
#include <fcntl.h>
#endif
#ifdef HAVE_SYS_IOCTL_H
#include <sys/ioctl.h>
#endif
#ifdef HAVE_LINUX_FD_H
#include <linux/fd.h>
#endif
#ifdef HAVE_LINUX_FS_H
#include <linux/fs.h>
#endif

#include "types.h"
#include "mst.h"
#include "debug.h"
#include "device.h"
#include "logging.h"
#include "misc.h"

#define DEV_FD(dev)	(*(int *)dev->d_private)

#if defined(__APPLE__) || defined(__DARWIN__)
#include <sys/disk.h>
#include <pthread.h>
#include <time.h>
/*
 * NTFS Manager patch: fast I/O on macOS raw (character) disk devices.
 *
 * Through /dev/diskN the kernel buffer cache splits every transfer into
 * small (16 KiB) requests, which caps a USB hard drive at ~20 MB/s.
 * /dev/rdiskN passes large requests straight to the drive, but has no
 * cache at all and only accepts block-aligned offsets and lengths.
 *
 * So, on a raw device:
 *  - large transfers (>= RC_DIRECT_MIN) go straight to the drive;
 *  - small ones (NTFS metadata: MFT records, bitmaps, index blocks) go
 *    through a small 4 KiB-block write-back cache. Dirty blocks are
 *    written back sorted and merged into large runs, at most RC_FLUSH_SEC
 *    after they were dirtied, on fsync, and on unmount;
 *  - everything is serialised by one mutex, so the cache and the direct
 *    path always agree.
 */

/* ---- optional I/O statistics (NTFSMANAGER_RAWIO_STATS=<file>) ---- */
#include <stdio.h>
static struct { long n; long long bytes; double sec; } st_rd, st_wr, st_sync;
static long st_hist_rd[8], st_hist_wr[8];	/* <4K,4K,8-16K,..,>=1M */
static double st_now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}
static int st_bucket(size_t c)
{
	int b = 0;
	if (c < 4096) return 0;
	for (c /= 4096; c > 1 && b < 6; c >>= 2) b++;
	return b + 1;
}
static ssize_t st_pread(int fd, void *b, size_t c, off_t o)
{
	double t = st_now(); ssize_t r = (pread)(fd, b, c, o);
	st_rd.n++; st_rd.bytes += c; st_rd.sec += st_now() - t;
	st_hist_rd[st_bucket(c)]++;
	return r;
}
static ssize_t st_pwrite(int fd, const void *b, size_t c, off_t o)
{
	double t = st_now(); ssize_t r = (pwrite)(fd, b, c, o);
	st_wr.n++; st_wr.bytes += c; st_wr.sec += st_now() - t;
	st_hist_wr[st_bucket(c)]++;
	return r;
}
static void st_dump(void)
{
	const char *f = getenv("NTFSMANAGER_RAWIO_STATS");
	FILE *o;
	int i;
	if (!f || !(o = fopen(f, "a")))
		return;
	fprintf(o, "reads  %ld  %.1f MB  %.3f s\nwrites %ld  %.1f MB  %.3f s\nsyncs  %ld  %.3f s\n",
		st_rd.n, st_rd.bytes / 1e6, st_rd.sec, st_wr.n, st_wr.bytes / 1e6,
		st_wr.sec, st_sync.n, st_sync.sec);
	fprintf(o, "size buckets  <4K 4K 8-16K 32-64K 128-256K 512K-1M 2-4M >4M\n  reads ");
	for (i = 0; i < 8; i++) fprintf(o, " %ld", st_hist_rd[i]);
	fprintf(o, "\n  writes");
	for (i = 0; i < 8; i++) fprintf(o, " %ld", st_hist_wr[i]);
	fprintf(o, "\n---\n");
	fclose(o);
}
#define pread(fd, b, c, o)	st_pread(fd, b, c, o)
#define pwrite(fd, b, c, o)	st_pwrite(fd, b, c, o)

#define RC_BLK		4096
#define RC_DIRECT_MIN	(64 * 1024)
#define RC_MAX_BLOCKS	16384		/* 64 MiB of cache */
#define RC_MAX_DIRTY	8192		/* write back at 32 MiB dirty */
#define RC_RUN_MAX	(1024 * 1024)	/* largest merged write-back */
#define RC_HASH_BITS	15
#define RC_FLUSH_SEC	1
#define RC_RA_BLKS_DEF	16		/* read-ahead on a cache miss: 64 KiB */
#define RC_WDIRECT_DEF	(64 * 1024)	/* writes below 64 KiB are buffered (larger: direct) */
static long rc_ra_blks = RC_RA_BLKS_DEF;	/* NTFSMANAGER_RA_KB */
static s64 rc_wdirect = RC_WDIRECT_DEF;		/* NTFSMANAGER_WDIRECT_KB */

struct rc_blk {
	s64 no;
	int dirty;
	struct rc_blk *hnext;
	struct rc_blk *prev, *next;	/* LRU list, head = most recent */
	char *data;
};

struct unix_io_priv {
	int fd;
	u32 bsize;		/* 0: not a raw device, plain pread/pwrite */
	s64 pos;		/* position for read()/write() emulation */
	s64 nblocks;		/* blocks [0, nblocks) may be cached */
	struct rc_blk *hash[1 << RC_HASH_BITS];
	struct rc_blk *lru_head, *lru_tail;
	long count, ndirty;
	time_t dirty_since;
	pthread_mutex_t lock;
	pthread_cond_t cond;
	pthread_t flusher;
	int stop, have_thread, have_lock, want_thread;
};
#define DEV_PRIV(dev)	((struct unix_io_priv *)dev->d_private)

/* Block-aligned I/O straight to the device (no cache). */
static s64 raw_pread(struct unix_io_priv *p, void *buf, s64 count, s64 offset)
{
	u32 bs = p->bsize;
	s64 start, end, len, got;
	char *tmp;

	if (!bs || (!(offset % bs) && !(count % bs)))
		return pread(p->fd, buf, count, offset);
	start = offset - (offset % bs);
	end = offset + count;
	if (end % bs)
		end += bs - (end % bs);
	len = end - start;
	if (posix_memalign((void **)&tmp, 4096, len)) {
		errno = ENOMEM;
		return -1;
	}
	got = pread(p->fd, tmp, len, start);
	if (got < 0) {
		free(tmp);
		return -1;
	}
	got -= offset - start;
	if (got > count)
		got = count;
	if (got < 0)
		got = 0;
	memcpy(buf, tmp + (offset - start), got);
	free(tmp);
	return got;
}

static s64 raw_pwrite(struct unix_io_priv *p, const void *buf, s64 count,
		s64 offset)
{
	u32 bs = p->bsize;
	s64 start, end, len, r;
	char *tmp;

	if (!bs || (!(offset % bs) && !(count % bs)))
		return pwrite(p->fd, buf, count, offset);
	start = offset - (offset % bs);
	end = offset + count;
	if (end % bs)
		end += bs - (end % bs);
	len = end - start;
	if (posix_memalign((void **)&tmp, 4096, len)) {
		errno = ENOMEM;
		return -1;
	}
	errno = 0;
	/* fetch the partially overwritten first and last blocks */
	if (offset != start && pread(p->fd, tmp, bs, start) != (ssize_t)bs)
		goto fail;
	if ((offset + count) != end) {
		if ((end - bs) != start || offset == start) {
			if (pread(p->fd, tmp + len - bs, bs, end - bs)
					!= (ssize_t)bs)
				goto fail;
		}
	}
	memcpy(tmp + (offset - start), buf, count);
	r = pwrite(p->fd, tmp, len, start);
	free(tmp);
	if (r != len) {
		if (r >= 0)
			errno = EIO;
		return -1;
	}
	return count;
fail:
	free(tmp);
	if (!errno)
		errno = EIO;
	return -1;
}

static unsigned rc_hash(s64 no)
{
	return (unsigned)(((u64)no * 0x9E3779B97F4A7C15ULL)
			>> (64 - RC_HASH_BITS));
}

static struct rc_blk *rc_find(struct unix_io_priv *p, s64 no)
{
	struct rc_blk *b;

	for (b = p->hash[rc_hash(no)]; b; b = b->hnext)
		if (b->no == no)
			return b;
	return NULL;
}

static void rc_lru_unlink(struct unix_io_priv *p, struct rc_blk *b)
{
	if (b->prev)
		b->prev->next = b->next;
	else
		p->lru_head = b->next;
	if (b->next)
		b->next->prev = b->prev;
	else
		p->lru_tail = b->prev;
	b->prev = b->next = NULL;
}

static void rc_lru_push(struct unix_io_priv *p, struct rc_blk *b)
{
	b->prev = NULL;
	b->next = p->lru_head;
	if (p->lru_head)
		p->lru_head->prev = b;
	p->lru_head = b;
	if (!p->lru_tail)
		p->lru_tail = b;
}

static void rc_touch(struct unix_io_priv *p, struct rc_blk *b)
{
	if (p->lru_head != b) {
		rc_lru_unlink(p, b);
		rc_lru_push(p, b);
	}
}

static void rc_set_dirty(struct unix_io_priv *p, struct rc_blk *b)
{
	if (!b->dirty) {
		b->dirty = 1;
		if (!p->ndirty++)
			p->dirty_since = time(NULL);
	}
}

static void rc_set_clean(struct unix_io_priv *p, struct rc_blk *b)
{
	if (b->dirty) {
		b->dirty = 0;
		if (!--p->ndirty)
			p->dirty_since = 0;
	}
}

static void rc_remove(struct unix_io_priv *p, struct rc_blk *b)
{
	struct rc_blk **pp = &p->hash[rc_hash(b->no)];

	while (*pp && *pp != b)
		pp = &(*pp)->hnext;
	if (*pp)
		*pp = b->hnext;
	rc_lru_unlink(p, b);
	rc_set_clean(p, b);
	p->count--;
	free(b->data);
	free(b);
}

static int rc_cmp(const void *a, const void *b)
{
	s64 x = (*(struct rc_blk * const *)a)->no;
	s64 y = (*(struct rc_blk * const *)b)->no;

	return x < y ? -1 : x > y;
}

/* Write back all dirty blocks, sorted and merged into large runs. */
static int rc_flush(struct unix_io_priv *p)
{
	struct rc_blk **v, *b;
	long n = 0, i, j, k, m;
	char *buf;
	ssize_t r;
	int ret = 0;

	if (!p->ndirty)
		return 0;
	v = malloc(p->ndirty * sizeof(*v));
	if (posix_memalign((void **)&buf, 4096, RC_RUN_MAX))
		buf = NULL;
	if (!v || !buf) {
		free(v);
		free(buf);
		errno = ENOMEM;
		return -1;
	}
	for (b = p->lru_head; b; b = b->next)
		if (b->dirty)
			v[n++] = b;
	qsort(v, n, sizeof(*v), rc_cmp);
	for (i = 0; i < n; i = j) {
		for (j = i, k = 0; j < n && k < RC_RUN_MAX / RC_BLK
				&& (j == i || v[j]->no == v[j - 1]->no + 1);
				j++, k++)
			memcpy(buf + k * RC_BLK, v[j]->data, RC_BLK);
		r = pwrite(p->fd, buf, k * RC_BLK, v[i]->no * RC_BLK);
		if (r != k * RC_BLK) {
			if (r >= 0)
				errno = EIO;
			ret = -1;
			break;
		}
		for (m = i; m < j; m++)
			rc_set_clean(p, v[m]);
	}
	free(v);
	free(buf);
	return ret;
}

static int rc_make_room(struct unix_io_priv *p)
{
	while (p->count >= RC_MAX_BLOCKS) {
		struct rc_blk *b = p->lru_tail;

		while (b && b->dirty)
			b = b->prev;
		if (!b) {
			if (rc_flush(p))
				return -1;
			continue;
		}
		rc_remove(p, b);
	}
	return 0;
}

static struct rc_blk *rc_insert(struct unix_io_priv *p, s64 no)
{
	struct rc_blk *b;
	unsigned h;

	if (rc_make_room(p))
		return NULL;
	b = calloc(1, sizeof(*b));
	if (!b || posix_memalign((void **)&b->data, 4096, RC_BLK)) {
		free(b);
		errno = ENOMEM;
		return NULL;
	}
	b->no = no;
	h = rc_hash(no);
	b->hnext = p->hash[h];
	p->hash[h] = b;
	rc_lru_push(p, b);
	p->count++;
	return b;
}

/* Drop every cached block, after writing back the dirty ones. */
static int rc_drop_all(struct unix_io_priv *p)
{
	int ret = rc_flush(p);

	while (p->lru_head)
		rc_remove(p, p->lru_head);
	return ret;
}

/* Make blocks [first, last] present in the cache, reading missing runs. */
static int rc_fill(struct unix_io_priv *p, s64 first, s64 last)
{
	s64 no, end, n, k;
	ssize_t r;
	char *tmp;

	for (no = first; no <= last; no++) {
		if (rc_find(p, no))
			continue;
		end = no;
		while (end < last && !rc_find(p, end + 1)
				&& end - no + 1 < RC_RUN_MAX / RC_BLK)
			end++;
		n = end - no + 1;
		if (posix_memalign((void **)&tmp, 4096, n * RC_BLK)) {
			errno = ENOMEM;
			return -1;
		}
		r = pread(p->fd, tmp, n * RC_BLK, no * RC_BLK);
		if (r != n * RC_BLK) {
			free(tmp);
			if (r >= 0)
				errno = EIO;
			return -1;
		}
		for (k = 0; k < n; k++) {
			struct rc_blk *b = rc_insert(p, no + k);

			if (!b) {
				free(tmp);
				return -1;
			}
			memcpy(b->data, tmp + k * RC_BLK, RC_BLK);
		}
		free(tmp);
		no = end;
	}
	return 0;
}

/*
 * Like rc_fill, but on a miss also reads ahead (default 64 KiB, chosen by a
 * real-drive sweep: 32/64/256 KiB on a 75%-full USB hard drive; 256 KiB
 * slowed folder listing badly when metadata was scattered).
 */
static int rc_fill_ra(struct unix_io_priv *p, s64 first, s64 last)
{
	s64 no, ra;

	for (no = first; no <= last; no++)
		if (!rc_find(p, no))
			break;
	if (no > last)
		return 0;		/* all cached */
	ra = last + rc_ra_blks;
	if (ra >= p->nblocks)
		ra = p->nblocks - 1;
	for (no = last + 1; no <= ra; no++)
		if (rc_find(p, no))
			break;
	return rc_fill(p, first, no - 1);
}

static s64 rc_pread(struct unix_io_priv *p, char *buf, s64 count, s64 off)
{
	s64 first, last, no, r;

	if (count <= 0)
		return 0;
	first = off / RC_BLK;
	last = (off + count - 1) / RC_BLK;
	if (last >= p->nblocks || count >= RC_DIRECT_MIN) {
		/* straight from the drive, then overlay unwritten changes */
		r = raw_pread(p, buf, count, off);
		if (r <= 0 || !p->ndirty)
			return r;
		last = (off + r - 1) / RC_BLK;
		for (no = first; no <= last && no < p->nblocks; no++) {
			struct rc_blk *b = rc_find(p, no);
			s64 bs, be;

			if (!b || !b->dirty)
				continue;
			bs = no == first ? off % RC_BLK : 0;
			be = no == last ? (off + r - 1) % RC_BLK + 1 : RC_BLK;
			memcpy(buf + no * RC_BLK + bs - off, b->data + bs,
					be - bs);
		}
		return r;
	}
	if (rc_fill_ra(p, first, last))
		return -1;
	for (no = first; no <= last; no++) {
		struct rc_blk *b = rc_find(p, no);
		s64 bs = no == first ? off % RC_BLK : 0;
		s64 be = no == last ? (off + count - 1) % RC_BLK + 1 : RC_BLK;

		memcpy(buf + no * RC_BLK + bs - off, b->data + bs, be - bs);
		rc_touch(p, b);
	}
	return count;
}

/* Write into the cache; the range must lie within [0, nblocks). */
static s64 rc_write_cached(struct unix_io_priv *p, const char *buf, s64 count,
		s64 off)
{
	s64 first = off / RC_BLK, last = (off + count - 1) / RC_BLK, no;

	for (no = first; no <= last; no++) {
		struct rc_blk *b = rc_find(p, no);
		s64 bs = no == first ? off % RC_BLK : 0;
		s64 be = no == last ? (off + count - 1) % RC_BLK + 1 : RC_BLK;

		if (!b) {
			if (bs == 0 && be == RC_BLK)
				b = rc_insert(p, no);	/* fully overwritten */
			else if (!rc_fill_ra(p, no, no))
				b = rc_find(p, no);
			if (!b)
				return -1;
		}
		memcpy(b->data + bs, buf + no * RC_BLK + bs - off, be - bs);
		rc_set_dirty(p, b);
		rc_touch(p, b);
	}
	if (p->ndirty >= RC_MAX_DIRTY && rc_flush(p))
		return -1;
	return count;
}

static s64 rc_pwrite(struct unix_io_priv *p, const char *buf, s64 count,
		s64 off)
{
	s64 first, last, head, tail, mfirst, mlast, no, r;

	if (count <= 0)
		return 0;
	first = off / RC_BLK;
	last = (off + count - 1) / RC_BLK;
	if (last >= p->nblocks) {
		/* end of the device (backup boot sector): write through */
		if (rc_drop_all(p))
			return -1;
		return raw_pwrite(p, buf, count, off);
	}
	if (count < rc_wdirect)
		return rc_write_cached(p, buf, count, off);

	/* large: partial edge blocks via the cache, the rest direct */
	head = off % RC_BLK ? RC_BLK - off % RC_BLK : 0;
	tail = (off + count) % RC_BLK;
	if (head && rc_write_cached(p, buf, head, off) < 0)
		return -1;
	if (tail && rc_write_cached(p, buf + count - tail, tail,
			off + count - tail) < 0)
		return -1;
	mfirst = (off + head) / RC_BLK;
	mlast = (off + count - tail) / RC_BLK - 1;
	if (mlast < mfirst)
		return count;
	for (no = mfirst; no <= mlast; no++) {
		struct rc_blk *b = rc_find(p, no);

		if (b) {	/* keep the cached copy current, now clean */
			memcpy(b->data, buf + no * RC_BLK - off, RC_BLK);
			rc_set_clean(p, b);
		}
	}
	r = pwrite(p->fd, buf + mfirst * RC_BLK - off,
			(mlast - mfirst + 1) * RC_BLK, mfirst * RC_BLK);
	if (r != (mlast - mfirst + 1) * RC_BLK) {
		if (r >= 0)
			errno = EIO;
		/* the cache now claims clean data the drive may lack */
		for (no = mfirst; no <= mlast; no++) {
			struct rc_blk *b = rc_find(p, no);

			if (b)
				rc_set_dirty(p, b);
		}
		return -1;
	}
	return count;
}

static void *rc_flusher(void *arg)
{
	struct unix_io_priv *p = arg;
	struct timespec ts;

	pthread_mutex_lock(&p->lock);
	while (!p->stop) {
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_sec += 1;
		pthread_cond_timedwait(&p->cond, &p->lock, &ts);
		if (p->ndirty && time(NULL) - p->dirty_since >= RC_FLUSH_SEC
				&& rc_flush(p))
			ntfs_log_perror("Delayed write to device failed");
	}
	pthread_mutex_unlock(&p->lock);
	return NULL;
}

/*
 * ntfs-3g forks into the background after the device is opened, and a
 * forked child keeps only the thread that called fork(). So the flusher is
 * started lazily on the first write in the process that does the writing,
 * and fork handlers keep the lock consistent and mark the thread as gone in
 * the child (one cached device per process).
 */
static struct unix_io_priv *rc_active;
static int rc_atfork_done;

static void rc_fork_prepare(void)
{
	if (rc_active && rc_active->have_lock)
		pthread_mutex_lock(&rc_active->lock);
}

static void rc_fork_parent(void)
{
	if (rc_active && rc_active->have_lock)
		pthread_mutex_unlock(&rc_active->lock);
}

static void rc_fork_child(void)
{
	if (rc_active && rc_active->have_lock) {
		rc_active->have_thread = 0;
		pthread_cond_init(&rc_active->cond, NULL);
		pthread_mutex_unlock(&rc_active->lock);
	}
}

/* Called with the lock held, before a cached write. */
static void rc_ensure_thread(struct unix_io_priv *p)
{
	if (p->want_thread && !p->have_thread && !p->stop
			&& !pthread_create(&p->flusher, NULL, rc_flusher, p))
		p->have_thread = 1;
}

static void rc_setup(struct unix_io_priv *p, int rw)
{
	u32 bs = 0;
	u64 nblk = 0;

	if (ioctl(p->fd, DKIOCGETBLOCKSIZE, &bs) || bs < 512 || bs > 65536
			|| (bs & (bs - 1)))
		bs = 4096;
	p->bsize = bs;
	{
		const char *e;
		long v;

		if ((e = getenv("NTFSMANAGER_RA_KB")) && (v = atol(e)) >= 0
				&& v <= 4096)
			rc_ra_blks = v * 1024 / RC_BLK;
		if ((e = getenv("NTFSMANAGER_WDIRECT_KB")) && (v = atol(e)) >= 4
				&& v <= 65536)
			rc_wdirect = (s64)v * 1024;
	}
	if (bs <= RC_BLK && !ioctl(p->fd, DKIOCGETBLOCKCOUNT, &nblk))
		p->nblocks = (s64)(nblk * bs / RC_BLK);
	pthread_mutex_init(&p->lock, NULL);
	pthread_cond_init(&p->cond, NULL);
	p->have_lock = 1;
	p->want_thread = rw;
	rc_active = p;
	if (!rc_atfork_done && !pthread_atfork(rc_fork_prepare,
			rc_fork_parent, rc_fork_child))
		rc_atfork_done = 1;
	if (getenv("NTFSMANAGER_RAWIO_DEBUG"))
		ntfs_log_info("raw device: block %u, cacheable %lld blocks\n",
				bs, (long long)p->nblocks);
}

/* Stop the flusher and write back everything. */
static int rc_shutdown(struct unix_io_priv *p)
{
	int ret;

	if (!p->have_lock)
		return 0;
	pthread_mutex_lock(&p->lock);
	p->stop = 1;
	pthread_cond_signal(&p->cond);
	pthread_mutex_unlock(&p->lock);
	if (p->have_thread)
		pthread_join(p->flusher, NULL);
	p->have_thread = 0;
	ret = rc_drop_all(p);
	st_dump();
	pthread_mutex_destroy(&p->lock);
	pthread_cond_destroy(&p->cond);
	p->have_lock = 0;
	if (rc_active == p)
		rc_active = NULL;
	return ret;
}

static s64 dev_pread(struct unix_io_priv *p, void *buf, s64 count, s64 off)
{
	s64 r;

	if (!p->bsize)
		return pread(p->fd, buf, count, off);
	pthread_mutex_lock(&p->lock);
	r = rc_pread(p, buf, count, off);
	pthread_mutex_unlock(&p->lock);
	return r;
}

static s64 dev_pwrite(struct unix_io_priv *p, const void *buf, s64 count,
		s64 off)
{
	s64 r;

	if (!p->bsize)
		return pwrite(p->fd, buf, count, off);
	pthread_mutex_lock(&p->lock);
	rc_ensure_thread(p);
	r = rc_pwrite(p, buf, count, off);
	pthread_mutex_unlock(&p->lock);
	return r;
}

static int dev_flush(struct unix_io_priv *p)
{
	int r;

	if (!p->bsize)
		return 0;
	pthread_mutex_lock(&p->lock);
	r = rc_flush(p);
	pthread_mutex_unlock(&p->lock);
	return r;
}
#else
struct unix_io_priv { int fd; u32 bsize; s64 pos; };
#define DEV_PRIV(dev)	((struct unix_io_priv *)dev->d_private)
#define dev_pread(p, b, c, o)	pread((p)->fd, b, c, o)
#define dev_pwrite(p, b, c, o)	pwrite((p)->fd, b, c, o)
#define dev_flush(p)		0
#define rc_shutdown(p)		0
#endif

/* Define to nothing if not present on this system. */
#ifndef O_EXCL
#	define O_EXCL 0
#endif

/**
 * fsync replacement which makes every effort to try to get the data down to
 * disk, using different means for different operating systems. Specifically,
 * it issues the proper fcntl for Mac OS X or does fsync where it is available
 * or as a last resort calls the fsync function. Information on this problem
 * was retrieved from:
 *   http://mirror.linux.org.au/pub/linux.conf.au/2007/video/talks/278.pdf
 */
static int ntfs_fsync(int fildes)
{
	int ret = -1;
#if defined(__APPLE__) || defined(__DARWIN__)
# ifndef F_FULLFSYNC
#  error "Mac OS X: F_FULLFSYNC is not defined. Either you didn't include fcntl.h or you're using an older, unsupported version of Mac OS X (pre-10.3)."
# endif
	/* 
	 * Apple has disabled fsync() for internal disk drives in OS X.
	 * To force a synchronization of disk contents, we use a Mac OS X
	 * specific fcntl, F_FULLFSYNC. 
	 */
	ret = fcntl(fildes, F_FULLFSYNC, NULL);
	if (ret) {
		/* 
		 * If we are not on a file system that supports this,
		 * then fall back to a plain fsync. 
		 */
		ret = fsync(fildes);
	}
#else
	ret = fsync(fildes);
#endif
	return ret;
}

/**
 * ntfs_device_unix_io_open - Open a device and lock it exclusively
 * @dev:
 * @flags:
 *
 * Description...
 *
 * Returns:
 */
static int ntfs_device_unix_io_open(struct ntfs_device *dev, int flags)
{
	struct flock flk;
	struct stat sbuf;
	int err;

	if (NDevOpen(dev)) {
		errno = EBUSY;
		return -1;
	}
	if (stat(dev->d_name, &sbuf)) {
		ntfs_log_perror("Failed to access '%s'", dev->d_name);
		return -1;
	}
	if (S_ISBLK(sbuf.st_mode))
		NDevSetBlock(dev);
	
	dev->d_private = ntfs_calloc(sizeof(struct unix_io_priv));
	if (!dev->d_private)
		return -1;
	/*
	 * Open file for exclusive access if mounting r/w.
	 * Fuseblk takes care about block devices.
	 */ 
	if (!NDevBlock(dev) && (flags & O_RDWR) == O_RDWR)
		flags |= O_EXCL;
	*(int*)dev->d_private = open(dev->d_name, flags);
	if (*(int*)dev->d_private == -1) {
		err = errno;
			/* if permission error and rw, retry read-only */
		if ((err == EACCES) && ((flags & O_RDWR) == O_RDWR))
			err = EROFS;
		goto err_out;
	}
#ifdef HAVE_LINUX_FS_H
		/* Check whether the device was forced read-only */
	if (NDevBlock(dev) && ((flags & O_RDWR) == O_RDWR)) {
		int r;
		int state;

		r = ioctl(DEV_FD(dev), BLKROGET, &state);
		if (!r && state) {
			err = EROFS;
			if (close(DEV_FD(dev)))
				err = errno;
			goto err_out;
   		}
	}
#endif
	
	if ((flags & O_RDWR) != O_RDWR)
		NDevSetReadOnly(dev);
	
	memset(&flk, 0, sizeof(flk));
	if (NDevReadOnly(dev))
		flk.l_type = F_RDLCK;
	else
		flk.l_type = F_WRLCK;
	flk.l_whence = SEEK_SET;
	flk.l_start = flk.l_len = 0LL;
	if (fcntl(DEV_FD(dev), F_SETLK, &flk)) {
		err = errno;
		ntfs_log_perror("Failed to %s lock '%s'", NDevReadOnly(dev) ? 
				"read" : "write", dev->d_name);
		if (close(DEV_FD(dev)))
			ntfs_log_perror("Failed to close '%s'", dev->d_name);
		goto err_out;
	}
	
#if defined(__APPLE__) || defined(__DARWIN__)
	if (S_ISCHR(sbuf.st_mode))
		rc_setup(DEV_PRIV(dev), !NDevReadOnly(dev));
#endif
	NDevSetOpen(dev);
	return 0;
err_out:
	free(dev->d_private);
	dev->d_private = NULL;
	errno = err;
	return -1;
}

/**
 * ntfs_device_unix_io_close - Close the device, releasing the lock
 * @dev:
 *
 * Description...
 *
 * Returns:
 */
static int ntfs_device_unix_io_close(struct ntfs_device *dev)
{
	struct flock flk;

	if (!NDevOpen(dev)) {
		errno = EBADF;
		ntfs_log_perror("Device %s is not open", dev->d_name);
		return -1;
	}
	if (rc_shutdown(DEV_PRIV(dev)))
		ntfs_log_perror("Failed to write back cached data to %s",
				dev->d_name);
	if (NDevDirty(dev))
		if (ntfs_fsync(DEV_FD(dev))) {
			ntfs_log_perror("Failed to fsync device %s", dev->d_name);
			return -1;
		}

	memset(&flk, 0, sizeof(flk));
	flk.l_type = F_UNLCK;
	flk.l_whence = SEEK_SET;
	flk.l_start = flk.l_len = 0LL;
	if (fcntl(DEV_FD(dev), F_SETLK, &flk))
		ntfs_log_perror("Could not unlock %s", dev->d_name);
	if (close(DEV_FD(dev))) {
		ntfs_log_perror("Failed to close device %s", dev->d_name);
		return -1;
	}
	NDevClearOpen(dev);
	free(dev->d_private);
	dev->d_private = NULL;
	return 0;
}

/**
 * ntfs_device_unix_io_seek - Seek to a place on the device
 * @dev:
 * @offset:
 * @whence:
 *
 * Description...
 *
 * Returns:
 */
static s64 ntfs_device_unix_io_seek(struct ntfs_device *dev, s64 offset,
		int whence)
{
	struct unix_io_priv *p = DEV_PRIV(dev);
	s64 r;

	if (!p->bsize)
		return lseek(DEV_FD(dev), offset, whence);
	if (whence == SEEK_SET)
		r = offset;
	else if (whence == SEEK_CUR)
		r = p->pos + offset;
	else {
		r = lseek(DEV_FD(dev), offset, whence);
		if (r < 0)
			return -1;
	}
	if (r < 0) {
		errno = EINVAL;
		return -1;
	}
	return p->pos = r;
}

/**
 * ntfs_device_unix_io_read - Read from the device, from the current location
 * @dev:
 * @buf:
 * @count:
 *
 * Description...
 *
 * Returns:
 */
static s64 ntfs_device_unix_io_read(struct ntfs_device *dev, void *buf,
		s64 count)
{
	struct unix_io_priv *p = DEV_PRIV(dev);
	s64 r;

	if (!p->bsize)
		return read(DEV_FD(dev), buf, count);
	r = dev_pread(p, buf, count, p->pos);
	if (r > 0)
		p->pos += r;
	return r;
}

/**
 * ntfs_device_unix_io_write - Write to the device, at the current location
 * @dev:
 * @buf:
 * @count:
 *
 * Description...
 *
 * Returns:
 */
static s64 ntfs_device_unix_io_write(struct ntfs_device *dev, const void *buf,
		s64 count)
{
	if (NDevReadOnly(dev)) {
		errno = EROFS;
		return -1;
	}
	NDevSetDirty(dev);
	{
		struct unix_io_priv *p = DEV_PRIV(dev);
		s64 r;

		if (!p->bsize)
			return write(DEV_FD(dev), buf, count);
		r = dev_pwrite(p, buf, count, p->pos);
		if (r > 0)
			p->pos += r;
		return r;
	}
}

/**
 * ntfs_device_unix_io_pread - Perform a positioned read from the device
 * @dev:
 * @buf:
 * @count:
 * @offset:
 *
 * Description...
 *
 * Returns:
 */
static s64 ntfs_device_unix_io_pread(struct ntfs_device *dev, void *buf,
		s64 count, s64 offset)
{
	return dev_pread(DEV_PRIV(dev), buf, count, offset);
}

/**
 * ntfs_device_unix_io_pwrite - Perform a positioned write to the device
 * @dev:
 * @buf:
 * @count:
 * @offset:
 *
 * Description...
 *
 * Returns:
 */
static s64 ntfs_device_unix_io_pwrite(struct ntfs_device *dev, const void *buf,
		s64 count, s64 offset)
{
	if (NDevReadOnly(dev)) {
		errno = EROFS;
		return -1;
	}
	NDevSetDirty(dev);
	return dev_pwrite(DEV_PRIV(dev), buf, count, offset);
}

/**
 * ntfs_device_unix_io_sync - Flush any buffered changes to the device
 * @dev:
 *
 * Description...
 *
 * Returns:
 */
static int ntfs_device_unix_io_sync(struct ntfs_device *dev)
{
	int res = 0;
	
	if (!NDevReadOnly(dev)) {
		double st_t = st_now();
		/*
		 * NTFSMANAGER_FSYNC: full (default) = write back the cache and flush the
		 * drive's own cache (F_FULLFSYNC); light = write back only; none = leave
		 * it to the 1 s background flush. NFS-based FUSE layers turn every file
		 * close into an fsync, which makes "full" very slow for small files.
		 */
		static int mode = -1;
		if (mode < 0) {
			const char *e = getenv("NTFSMANAGER_FSYNC");
			mode = !e ? 0 : !strcmp(e, "light") ? 1 : !strcmp(e, "none") ? 2 : 0;
		}
		res = mode == 2 ? 0 : dev_flush(DEV_PRIV(dev));
		if (!res && mode == 0)
			res = ntfs_fsync(DEV_FD(dev));
		st_sync.n++; st_sync.sec += st_now() - st_t;
		if (res)
			ntfs_log_perror("Failed to sync device %s", dev->d_name);
		else
			NDevClearDirty(dev);
	}
	return res;
}

/**
 * ntfs_device_unix_io_stat - Get information about the device
 * @dev:
 * @buf:
 *
 * Description...
 *
 * Returns:
 */
static int ntfs_device_unix_io_stat(struct ntfs_device *dev, struct stat *buf)
{
	return fstat(DEV_FD(dev), buf);
}

/**
 * ntfs_device_unix_io_ioctl - Perform an ioctl on the device
 * @dev:
 * @request:
 * @argp:
 *
 * Description...
 *
 * Returns:
 */
static int ntfs_device_unix_io_ioctl(struct ntfs_device *dev,
		unsigned long request, void *argp)
{
	return ioctl(DEV_FD(dev), request, argp);
}

/**
 * Device operations for working with unix style devices and files.
 */
struct ntfs_device_operations ntfs_device_unix_io_ops = {
	.open		= ntfs_device_unix_io_open,
	.close		= ntfs_device_unix_io_close,
	.seek		= ntfs_device_unix_io_seek,
	.read		= ntfs_device_unix_io_read,
	.write		= ntfs_device_unix_io_write,
	.pread		= ntfs_device_unix_io_pread,
	.pwrite		= ntfs_device_unix_io_pwrite,
	.sync		= ntfs_device_unix_io_sync,
	.stat		= ntfs_device_unix_io_stat,
	.ioctl		= ntfs_device_unix_io_ioctl,
};

/* Modified by AgentPrime Ltd, November 2026 (macOS raw disk access, read-ahead, Mac label names stored with U+F022 for the colon). Changes licensed under the GNU GPL version 2. See ../ntfs-3g-*.patch for the exact changes. */
