/*
 * Copyright (c) 2015 Grzegorz Kostka (kostka.grzegorz@gmail.com)
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * - Redistributions of source code must retain the above copyright
 *   notice, this list of conditions and the following disclaimer.
 * - Redistributions in binary form must reproduce the above copyright
 *   notice, this list of conditions and the following disclaimer in the
 *   documentation and/or other materials provided with the distribution.
 * - The name of the author may not be used to endorse or promote products
 *   derived from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */


#include <ext4_config.h>
#include <ext4_blockdev.h>
#include <ext4_errno.h>
#include "types.h"
#include "defs.h"
#include "param.h"
#include "buf.h"
#include "blockdev.h"
#include "debug.h"
#include "thread.h"
#include "sleeplock.h"

#ifndef BSIZE
#define BSIZE 512
#endif

/* lwext4's block cache calls bdev->lock/bdev->unlock around its cache
 * management; a real lock is required for multi-threaded access. It must
 * be a sleeplock: it is held while the block device does I/O (which can
 * sleep in the bio layer). */
static struct sleeplock ext4_blockdev_slock;

static int blockdev_lock_impl(void) {
    acquiresleep(&ext4_blockdev_slock);
    return EOK;
}

static int blockdev_unlock_impl(void) {
    releasesleep(&ext4_blockdev_slock);
    return EOK;
}

/**********************BLOCKDEV INTERFACE**************************************/
static int blockdev_open(struct ext4_blockdev *bdev);
static int blockdev_bread(struct ext4_blockdev *bdev, void *buf, uint64_t blk_id,
			 uint32_t blk_cnt);
static int blockdev_bwrite(struct ext4_blockdev *bdev, const void *buf,
			  uint64_t blk_id, uint32_t blk_cnt);
static int blockdev_close(struct ext4_blockdev *bdev);
static int blockdev_lock(struct ext4_blockdev *bdev);
static int blockdev_unlock(struct ext4_blockdev *bdev);

/******************************************************************************/
/* per-unit block devices (the mount batch): each virtio disk unit gets
 * its own ext4_blockdev bound to bio dev ROOTDEV + unit. lwext4 hands
 * the bdev pointer back on every callback, so the unit (and with it
 * the bio dev number) is recovered from the pointer's array slot. */
static uint8_t blockdev_bbuf[BLOCKDEV_MAX_UNITS][BSIZE];
static struct ext4_blockdev_iface blockdev_iface = {
    .open = blockdev_open,
    .bread = blockdev_bread,
    .bwrite = blockdev_bwrite,
    .close = blockdev_close,
    .lock = blockdev_lock,
    .unlock = blockdev_unlock,
    .ph_bsize = BSIZE,
    .ph_bcnt = (uint64)1 << 32,
    .ph_bbuf = blockdev_bbuf[0],   /* lwext4 writes cache lines through
                                    * the iface's ph_bbuf -- shared by
                                    * the units (calls are serialized
                                    * by the mp lock) */
};
static struct ext4_blockdev blockdevs[BLOCKDEV_MAX_UNITS] = {
    [0 ... BLOCKDEV_MAX_UNITS - 1] = {
        .bdif = &blockdev_iface,
        .part_offset = 0,
        .part_size = ((uint64)1 << 32) * BSIZE,
    },
};

static int
blockdev_unit(struct ext4_blockdev *bdev)
{
    int unit = bdev - blockdevs;
    if(unit < 0 || unit >= BLOCKDEV_MAX_UNITS)
        return 0;
    return unit;
}

/******************************************************************************/
static int blockdev_open(struct ext4_blockdev *bdev)
{
	initsleeplock(&ext4_blockdev_slock, "ext4_bd");
	return EOK;
}

/******************************************************************************/

/* Max buffers held at once for a batched request. xv6's bcache has
 * NBUF (30) entries; 8 (one 4096-byte ext4 block) leaves plenty of
 * headroom for concurrent holders. */
#define BATCH_MAX 8

static int blockdev_bread(struct ext4_blockdev *bdev, void *buf, uint64_t blk_id,
			 uint32_t blk_cnt)
{
	uint64 bp = (uint64)buf;
	int dev = ROOTDEV + blockdev_unit(bdev);

	/* Fast path: when every block in a run is missing from the xv6
	 * buffer cache (typical for sequential 4096-byte reads), submit
	 * them as one batched virtio request - one sleep instead of
	 * blk_cnt. Mixed hit/miss falls back to per-block bread. */
	while (blk_cnt >= 2) {
		uint32_t n = blk_cnt < BATCH_MAX ? blk_cnt : BATCH_MAX;
		struct buf *bs[BATCH_MAX];
		bool all_miss = true;

		for (uint32_t i = 0; i < n; i++) {
			bs[i] = bget(dev, blk_id + i);
			if (bs[i] == 0) {
				/* buffer pool exhausted: unwind what we hold */
				while (i > 0)
					brelse(bs[--i]);
				return EIO;
			}
			if (bs[i]->valid)
				all_miss = false;
		}

		if (all_miss) {
			if (virtio_disk_rw_bufs(bs, n, 0) != 0) {
				for (uint32_t i = 0; i < n; i++)
					brelse(bs[i]);
				return EIO;
			}
			for (uint32_t i = 0; i < n; i++) {
				bs[i]->valid = 1;
				memmove((void *)bp, bs[i]->data, BSIZE);
				bp += BSIZE;
				brelse(bs[i]);
			}
			blk_id += n;
			blk_cnt -= n;
			continue;
		}

		/* cache hit somewhere in the run: per-block path */
		for (uint32_t i = 0; i < n; i++)
			brelse(bs[i]);
		break;
	}

	for(uint32_t i = 0; i < blk_cnt; i++) {
		struct buf *b = bread(dev, blk_id + i);
		if (!b) {
			/* device read failure; lwext4 propagates EIO */
			return EIO;
		}
		memmove((void*)bp, b->data, BSIZE);
		bp += BSIZE;
		brelse(b);
	}
	return EOK;
}


/******************************************************************************/
static int blockdev_bwrite(struct ext4_blockdev *bdev, const void *buf,
			  uint64_t blk_id, uint32_t blk_cnt)
{
	uint64 bp = (uint64)buf;
	int dev = ROOTDEV + blockdev_unit(bdev);
	/* Batch runs of consecutive 512-byte blocks (one 4096-byte ext4
	 * block = 8) into a single virtio request: one sleep/interrupt
	 * round-trip instead of eight. */
	while (blk_cnt) {
		uint32_t n = blk_cnt < BATCH_MAX ? blk_cnt : BATCH_MAX;
		struct buf *bs[BATCH_MAX];

		for (uint32_t i = 0; i < n; i++) {
			bs[i] = bget(dev, blk_id + i);
			if (bs[i] == 0) {
				while (i > 0)
					brelse(bs[--i]);
				return EIO;
			}
			memmove(bs[i]->data, (void*)(bp + i * BSIZE), BSIZE);
		}

		if (virtio_disk_rw_bufs(bs, n, 1) != 0) {
			/* device write failure; lwext4 propagates EIO */
			for (uint32_t i = 0; i < n; i++)
				brelse(bs[i]);
			return EIO;
		}

		for (uint32_t i = 0; i < n; i++)
			brelse(bs[i]);
		bp += n * BSIZE;
		blk_id += n;
		blk_cnt -= n;
	}

	return EOK;
}
/******************************************************************************/
static int blockdev_close(struct ext4_blockdev *bdev)
{
	/*blockdev_close: skeleton*/
	return EOK;
}

static int blockdev_lock(struct ext4_blockdev *bdev)
{
	return blockdev_lock_impl();
}

static int blockdev_unlock(struct ext4_blockdev *bdev)
{
	return blockdev_unlock_impl();
}

/******************************************************************************/
struct ext4_blockdev *ext4_blockdev_get(int unit)
{
	if(unit < 0 || unit >= BLOCKDEV_MAX_UNITS)
		return 0;
	return &blockdevs[unit];
}
/******************************************************************************/

