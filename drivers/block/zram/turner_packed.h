// SPDX-License-Identifier: GPL-2.0
/* Experimental volatile backing store for zram0, ARM64 4K pages.
 * Tags, placement and keys live in RAM only. No persistent format.
 */
#include <crypto/aead.h>
#include <linux/random.h>
#include <linux/scatterlist.h>

#define PACKED_MAX 64
#define PACKED_TAG 16

struct packed_block {
	refcount_t refs;
	unsigned long block;
	u64 sequence;
	u8 tag[PACKED_TAG];
};

struct packed_io {
	struct page *pages;
	struct aead_request *req;
};

static struct crypto_aead *packed_tfm;
static struct packed_io packed_reader, packed_writer;
static DEFINE_MUTEX(packed_read_lock);
/* Direct mapped, ciphertext only. Non-repeating sequence numbers prevent
 * stale hits when a backing block is released, reused or reset.
 */
static struct {
	u64 sequence;
	u8 data[PAGE_SIZE];
} packed_cache[8];
/* zram_index_mutex serializes writers, including across hot remove/add. */
static u64 packed_sequence;

static void packed_io_free(struct packed_io *io)
{
	if (io->pages) {
		memzero_explicit(page_address(io->pages), 2 * PAGE_SIZE);
		__free_pages(io->pages, 1);
	}
	if (io->req)
		aead_request_free(io->req);
}

static void packed_destroy(void)
{
	memzero_explicit(packed_cache, sizeof(packed_cache));
	packed_io_free(&packed_reader);
	packed_io_free(&packed_writer);
	if (!IS_ERR_OR_NULL(packed_tfm))
		crypto_free_aead(packed_tfm);
}

static int packed_io_init(struct packed_io *io)
{
	io->pages = alloc_pages(GFP_KERNEL | __GFP_ZERO, 1);
	io->req = aead_request_alloc(packed_tfm, GFP_KERNEL);
	return io->pages && io->req ? 0 : -ENOMEM;
}

static int packed_init(void)
{
	u8 key[32];
	int ret;

	if (!rng_is_initialized())
		return -EAGAIN;
	packed_tfm = crypto_alloc_aead("gcm(aes)", 0, CRYPTO_ALG_ASYNC);
	if (IS_ERR(packed_tfm))
		return PTR_ERR(packed_tfm);
	if (crypto_aead_ivsize(packed_tfm) != 12)
		return -EINVAL;
	get_random_bytes(key, sizeof(key));
	ret = crypto_aead_setkey(packed_tfm, key, sizeof(key));
	memzero_explicit(key, sizeof(key));
	if (!ret)
		ret = crypto_aead_setauthsize(packed_tfm, PACKED_TAG);
	if (!ret)
		ret = packed_io_init(&packed_reader);
	if (!ret)
		ret = packed_io_init(&packed_writer);
	return ret;
}

static int packed_crypt(struct packed_io *io, struct packed_block *b, bool write)
{
	struct scatterlist sg;
	u8 iv[12] = {};
	u8 *tag = page_address(io->pages) + PAGE_SIZE;
	int ret;

	memcpy(iv + 4, &b->sequence, sizeof(b->sequence));
	if (!write)
		memcpy(tag, b->tag, PACKED_TAG);
	sg_init_one(&sg, page_address(io->pages), PAGE_SIZE + PACKED_TAG);
	aead_request_set_callback(io->req, 0, NULL, NULL);
	aead_request_set_ad(io->req, 0);
	aead_request_set_crypt(io->req, &sg, &sg, write ? PAGE_SIZE :
			       PAGE_SIZE + PACKED_TAG, iv);
	ret = write ? crypto_aead_encrypt(io->req) : crypto_aead_decrypt(io->req);
	if (!ret && write)
		memcpy(b->tag, tag, PACKED_TAG);
	return ret;
}

static void packed_put(struct zram *zram, struct packed_block *b)
{
	if (refcount_dec_and_test(&b->refs)) {
		free_block_bdev(zram, b->block);
		kfree(b);
	}
}

/* Slot lock held on entry. Pin the block across I/O and drop the lock. */
static int packed_read(struct zram *zram, u32 i, struct page *page)
{
	struct packed_block *b = zram->table[i].packed;
	u64 desc = zram_get_element(zram, i);
	unsigned int off = desc & 0xfff, len = (desc >> 12) & 0x1fff;
	unsigned int prio = (desc >> 25) & 0xff;
	unsigned int slot = b->sequence % ARRAY_SIZE(packed_cache);
	struct packed_io *io = &packed_reader;
	void *src = page_address(io->pages) + off;
	int ret;

	refcount_inc(&b->refs);
	zram_slot_unlock(zram, i);
	mutex_lock(&packed_read_lock);
	if (packed_cache[slot].sequence == b->sequence) {
		memcpy(page_address(io->pages), packed_cache[slot].data, PAGE_SIZE);
		ret = 0;
	} else {
		atomic64_inc(&zram->stats.bd_reads);
		ret = read_from_bdev_sync(zram, io->pages, b->block);
		if (!ret) {
			packed_cache[slot].sequence = 0;
			memcpy(packed_cache[slot].data, page_address(io->pages), PAGE_SIZE);
		}
	}
	if (!ret) {
		ret = packed_crypt(io, b, false);
		packed_cache[slot].sequence = ret ? 0 : b->sequence;
	}
	if (!ret) {
		if (!len || off + len > PAGE_SIZE || prio >= ARRAY_SIZE(zram->comps)) {
			ret = -EIO;
		} else if (len == PAGE_SIZE) {
			memcpy(page_address(page), src, PAGE_SIZE);
		} else {
			struct zcomp_strm *strm = zcomp_stream_get(zram->comps[prio]);

			ret = zcomp_decompress(strm, src, len, page_address(page));
			zcomp_stream_put(zram->comps[prio]);
		}
	}
	memzero_explicit(page_address(io->pages), PAGE_SIZE + PACKED_TAG);
	mutex_unlock(&packed_read_lock);
	packed_put(zram, b);
	return ret;
}

struct packed_item {
	u32 index;
	u16 off, len;
	u8 prio;
};

static int packed_submit(struct zram *zram, struct packed_block *b)
{
	struct bio_vec bv;
	struct bio bio;
	int ret;

	if (packed_sequence == U64_MAX)
		return -EOVERFLOW;
	b->sequence = ++packed_sequence;
	ret = packed_crypt(&packed_writer, b, true);
	if (ret)
		return ret;
	spin_lock(&zram->wb_limit_lock);
	if (!zram->wb_limit_enable || !zram->bd_wb_limit) {
		spin_unlock(&zram->wb_limit_lock);
		return -EDQUOT;
	}
	zram->bd_wb_limit--;
	spin_unlock(&zram->wb_limit_lock);
	bio_init(&bio, zram->bdev, &bv, 1, REQ_OP_WRITE | REQ_SYNC);
	bio.bi_iter.bi_sector = b->block * (PAGE_SIZE >> 9);
	__bio_add_page(&bio, packed_writer.pages, PAGE_SIZE, 0);
	ret = submit_bio_wait(&bio);
	bio_uninit(&bio);
	if (!ret)
		atomic64_inc(&zram->stats.bd_writes);
	return ret;
}

/* Return bytes committed, never credit a slot freed or accessed during I/O. */
static int packed_send(struct zram *zram, u32 *pos, u32 count,
		       u64 owner, u64 remaining)
{
	struct packed_item items[PACKED_MAX];
	struct packed_block *b;
	unsigned int n = 0, used = 0, committed = 0;
	void *data = page_address(packed_writer.pages);
	int ret = 0;

	while (*pos < count && n < PACKED_MAX && used < remaining) {
		u32 i = *pos;
		unsigned int len;

		if (!(i & 255)) {
			cond_resched();
			if (signal_pending(current))
				break;
		}
		zram_slot_lock(zram, i);
		len = group_bytes(zram, i, owner);
		if (len > PAGE_SIZE - used) {
			zram_slot_unlock(zram, i);
			break;
		}
		if (len) {
			unsigned long h = zram_get_handle(zram, i);
			void *src = zs_map_object(zram->mem_pool, h, ZS_MM_RO);

			memcpy(data + used, src, len);
			zs_unmap_object(zram->mem_pool, h);
			items[n++] = (struct packed_item){ i, used, len,
							   zram_get_priority(zram, i) };
			used += len;
			zram_set_flag(zram, i, ZRAM_UNDER_WB);
			zram_set_flag(zram, i, ZRAM_IDLE);
		}
		zram_slot_unlock(zram, i);
		(*pos)++;
	}
	if (!n)
		return *pos == count ? 0 : -EINTR;
	memset(data + used, 0, PAGE_SIZE - used);
	b = kzalloc(sizeof(*b), GFP_NOIO);
	if (!b) {
		ret = -ENOMEM;
	} else if (!(b->block = alloc_block_bdev(zram))) {
		kfree(b);
		b = NULL;
		ret = -ENOSPC;
	} else {
		refcount_set(&b->refs, 1);
		ret = packed_submit(zram, b);
	}
	memzero_explicit(data, PAGE_SIZE + PACKED_TAG);
	while (n) {
		struct packed_item *item = &items[--n];
		u32 i = item->index;

		zram_slot_lock(zram, i);
		if (!ret && zram_test_flag(zram, i, ZRAM_IDLE) &&
		    zram->table[i].owner_serial == owner && zram_allocated(zram, i)) {
			zram_free_page(zram, i);
			refcount_inc(&b->refs);
			zram->table[i].packed = b;
			zram_set_element(zram, i, PACKED_MARK | item->off |
					 ((u64)item->len << 12) | ((u64)item->prio << 25));
			zram_set_flag(zram, i, ZRAM_WB);
			atomic64_inc(&zram->stats.pages_stored);
			committed += item->len;
		}
		zram_clear_flag(zram, i, ZRAM_UNDER_WB);
		zram_clear_flag(zram, i, ZRAM_IDLE);
		zram_clear_idle_count(zram, i);
		zram_slot_unlock(zram, i);
	}
	if (b)
		packed_put(zram, b);
	return ret ? ret : (int)committed;
}
