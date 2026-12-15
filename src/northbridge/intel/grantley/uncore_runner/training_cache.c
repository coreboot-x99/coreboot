/* SPDX-License-Identifier: GPL-2.0-only */

#include <console/console.h>
#include <commonlib/endian.h>
#include <mrc_cache.h>
#include <stdint.h>
#include <string.h>
#include <commonlib/helpers.h>
#undef NULL
#include "pei_services.h"

/*
 * UncoreInitPeim exports its trained memory configuration as raw GUID HOB
 * chunks and, on a later boot, reads it back from EFI variables
 * "MemoryConfig0..N" in EFI-compressed form. coreboot keeps the raw export in
 * RW_MRC_CACHE and serves it back verbatim so the module takes its fast path.
 *
 * The module validates the restored data itself (CRC16, PPIN, DIMM identity,
 * boot date); corrupt or stale data simply falls back to full training.
 */

#define GRANTLEY_MRC_CACHE_VERSION	1
#define GRANTLEY_PAGE_SIZE		4096U

/*
 * A full export chunk is a GUID HOB whose payload is GRANTLEY_CACHE_CHUNK
 * bytes: the HOB length includes the 24-byte EFI_HOB_GUID_TYPE header and is
 * already 8-byte aligned. Size the scratch area from the real overhead; the
 * old 8-byte estimate was too small once eight full chunks were used.
 */
#define GRANTLEY_EXPORT_CHUNK_LENGTH \
	ALIGN_UP((UINTN)GRANTLEY_CACHE_CHUNK + sizeof(EFI_HOB_GUID_TYPE), 8)
#define GRANTLEY_EXPORT_MAX_BYTES \
	((UINTN)GRANTLEY_CACHE_MAX_CHUNKS * GRANTLEY_EXPORT_CHUNK_LENGTH)
/* Keep the HOB list out of the packing buffer so save() never corrupts HOBs. */
#define GRANTLEY_CACHE_PACK_SIZE \
	ALIGN_UP(GRANTLEY_EXPORT_MAX_BYTES, GRANTLEY_PAGE_SIZE)

/* Export HOB GUID (1de25879-6e2a-4d72-a768-288ccb9fa719). */
static const EFI_GUID grantley_export_guid = {
	0x1de25879, 0x6e2a, 0x4d72,
	{ 0xa7, 0x68, 0x28, 0x8c, 0xcb, 0x9f, 0xa7, 0x19 }
};

/* "MemoryConfigN" variable GUID (80dbd530-b74c-4f11-8c03-418665532831). */
static const EFI_GUID grantley_memcfg_guid = {
	0x80dbd530, 0xb74c, 0x4f11,
	{ 0x8c, 0x03, 0x41, 0x86, 0x65, 0x53, 0x28, 0x31 }
};

static bool export_chunk_valid(const struct grantley_uncore_state *state,
			       UINTN index, bool check_guid)
{
	const uint8_t *base;
	const EFI_HOB_GENERIC_HEADER *h;
	uintptr_t offset;
	UINTN expected;

	if (!state || index >= state->cache_chunk_count ||
	    !state->hob_list || !state->cache_chunk[index].hob)
		return false;

	base = state->hob_list;
	if ((uintptr_t)state->cache_chunk[index].hob < (uintptr_t)base)
		return false;
	offset = (uintptr_t)state->cache_chunk[index].hob - (uintptr_t)base;
	if (offset > state->hob_size ||
	    state->hob_size - offset < sizeof(*h))
		return false;

	h = state->cache_chunk[index].hob;
	if (h->HobType != EFI_HOB_TYPE_GUID_EXTENSION || h->Reserved)
		return false;
	if (state->cache_chunk[index].payload > GRANTLEY_CACHE_CHUNK)
		return false;
	expected = ALIGN_UP(state->cache_chunk[index].payload +
			    sizeof(EFI_HOB_GUID_TYPE), 8);
	if (expected < sizeof(EFI_HOB_GUID_TYPE) || h->HobLength != expected ||
	    h->HobLength > state->hob_size - offset)
		return false;
	if (check_guid &&
	    memcmp(&((const EFI_HOB_GUID_TYPE *)h)->Name,
		   &grantley_export_guid, sizeof(EFI_GUID)))
		return false;
	return true;
}

/*
 * The export is one uninterrupted run of GUID HOBs: full 0xF000-byte chunks
 * followed by one shorter tail. CreateHob() sees the length before the module
 * writes the GUID, so the first chunk is provisional; every following chunk
 * and every saved chunk is checked for a valid HOB header and export GUID.
 */
bool grantley_training_cache_is_export(const struct grantley_uncore_state *state,
				       UINT16 type, UINT16 length)
{
	if (!state || !state->cache_scratch ||
	    type != EFI_HOB_TYPE_GUID_EXTENSION ||
	    length <= sizeof(EFI_HOB_GUID_TYPE))
		return false;

	UINTN payload = length - sizeof(EFI_HOB_GUID_TYPE);
	UINTN n = state->cache_chunk_count;

	if (n >= GRANTLEY_CACHE_MAX_CHUNKS)
		return false;
	if (!n)
		return payload == GRANTLEY_CACHE_CHUNK;
	/* Never extend a run whose previous chunk is malformed or already a tail. */
	if (!export_chunk_valid(state, n - 1, true) ||
	    state->cache_chunk[n - 1].payload != GRANTLEY_CACHE_CHUNK)
		return false;
	if (payload == GRANTLEY_CACHE_CHUNK)
		return true;
	return payload < GRANTLEY_CACHE_CHUNK;
}

static bool append_hob(struct grantley_uncore_state *state, UINT16 type,
		       UINT16 length, void **hob)
{
	UINTN aligned = ALIGN_UP((UINTN)length, 8);
	EFI_HOB_GENERIC_HEADER *new_hob, *end_hob;
	EFI_HOB_HANDOFF_INFO_TABLE *hit;

	if (!state || !hob || aligned < sizeof(EFI_HOB_GENERIC_HEADER) ||
	    aligned > 0xffffU)
		return false;
	if (!state->hob_list || state->hob_allocated > state->hob_size)
		return false;
	if (state->hob_size - state->hob_allocated <
	    aligned + sizeof(EFI_HOB_GENERIC_HEADER))
		return false;

	new_hob = (EFI_HOB_GENERIC_HEADER *)
		((uint8_t *)state->hob_list + state->hob_allocated);
	memset(new_hob, 0, aligned);
	new_hob->HobType = type;
	new_hob->HobLength = (UINT16)aligned;
	new_hob->Reserved = 0;

	state->hob_allocated += aligned;
	end_hob = (EFI_HOB_GENERIC_HEADER *)
		((uint8_t *)state->hob_list + state->hob_allocated);
	end_hob->HobType = EFI_HOB_TYPE_END_OF_HOB_LIST;
	end_hob->HobLength = sizeof(EFI_HOB_GENERIC_HEADER);
	end_hob->Reserved = 0;

	hit = state->hob_list;
	hit->EfiEndOfHobList = (EFI_PHYSICAL_ADDRESS)(uintptr_t)end_hob;
	hit->EfiFreeMemoryBottom = hit->EfiEndOfHobList + sizeof(*end_hob);
	*hob = new_hob;
	return true;
}

/*
 * Move the HOB list into the reserved DRAM window before appending the first
 * export chunk. Export HOBs are then ordinary HOB-list members (GetHobList(),
 * HIT and hob_allocated all agree), while the CAR arena stays untouched. The
 * DRAM window holds the packing buffer followed by the grown HOB arena.
 */
static bool relocate_hob_list(struct grantley_uncore_state *state)
{
	const uint8_t *old_list;
	const EFI_HOB_HANDOFF_INFO_TABLE *old_hit;
	const EFI_HOB_GENERIC_HEADER *old_end;
	uint8_t *new_scratch, *new_list;
	EFI_HOB_HANDOFF_INFO_TABLE *new_hit;
	uint64_t base, dram_end;
	UINTN used, hob_cap, total, avail;

	if (state->cache_hob_relocated)
		return true;
	if (!state->dram_initialized || !state->hob_list || !state->hob_size ||
	    !state->cache_scratch)
		return false;
	if (state->hob_allocated > state->hob_size ||
	    state->hob_size - state->hob_allocated <
	    sizeof(EFI_HOB_GENERIC_HEADER))
		return false;
	used = state->hob_allocated + sizeof(EFI_HOB_GENERIC_HEADER);
	if (used > state->hob_size)
		return false;

	old_list = state->hob_list;
	old_hit = (const EFI_HOB_HANDOFF_INFO_TABLE *)old_list;
	if (old_hit->Header.HobType != EFI_HOB_TYPE_HANDOFF ||
	    old_hit->Header.HobLength < sizeof(*old_hit))
		return false;
	old_end = (const EFI_HOB_GENERIC_HEADER *)(old_list + state->hob_allocated);
	if (old_end->HobType != EFI_HOB_TYPE_END_OF_HOB_LIST ||
	    old_end->HobLength != sizeof(*old_end))
		return false;

	if (state->dram_base > UINT64_MAX - state->dram_size)
		return false;
	dram_end = state->dram_base + state->dram_size;
	base = ALIGN_UP(state->dram_base, GRANTLEY_PAGE_SIZE);
	if (base < state->dram_base || base >= dram_end)
		return false;
	avail = dram_end - base;
	if (state->hob_size > SIZE_MAX - GRANTLEY_EXPORT_MAX_BYTES)
		return false;
	hob_cap = state->hob_size + GRANTLEY_EXPORT_MAX_BYTES;
	if (GRANTLEY_CACHE_PACK_SIZE > SIZE_MAX - hob_cap)
		return false;
	if (GRANTLEY_CACHE_PACK_SIZE + hob_cap > SIZE_MAX - GRANTLEY_PAGE_SIZE)
		return false;
	total = ALIGN_UP(GRANTLEY_CACHE_PACK_SIZE + hob_cap, GRANTLEY_PAGE_SIZE);
	if (total > avail)
		return false;

	new_scratch = (uint8_t *)(uintptr_t)base;
	new_list = new_scratch + GRANTLEY_CACHE_PACK_SIZE;
	memcpy(new_list, old_list, used);

	/* Keep the runner's PlatformInfo pointer valid across the move. */
	if (state->platform_info &&
	    (uintptr_t)state->platform_info >= (uintptr_t)old_list &&
	    (uintptr_t)state->platform_info < (uintptr_t)old_list + used)
		state->platform_info = new_list +
			((uintptr_t)state->platform_info - (uintptr_t)old_list);

	new_hit = (EFI_HOB_HANDOFF_INFO_TABLE *)new_list;
	new_hit->EfiMemoryBottom = (EFI_PHYSICAL_ADDRESS)(uintptr_t)new_list;
	new_hit->EfiMemoryTop = (EFI_PHYSICAL_ADDRESS)(uintptr_t)new_list + hob_cap;
	new_hit->EfiFreeMemoryTop = new_hit->EfiMemoryTop;
	new_hit->EfiEndOfHobList =
		(EFI_PHYSICAL_ADDRESS)(uintptr_t)new_list + state->hob_allocated;
	new_hit->EfiFreeMemoryBottom =
		new_hit->EfiEndOfHobList + sizeof(EFI_HOB_GENERIC_HEADER);

	state->hob_list = new_list;
	state->hob_size = hob_cap;
	state->cache_scratch = new_scratch;
	state->cache_scratch_cap = total;
	state->cache_scratch_used = 0;
	state->cache_hob_relocated = true;
	return true;
}

/*
 * Place an export chunk in the HOB list backed by DRAM and remember it; the
 * module fills in the GUID and payload after this returns.
 */
bool grantley_training_cache_redirect(struct grantley_uncore_state *state,
				      UINT16 length, UINT16 aligned_length,
				      void **hob)
{
	void *new_hob;
	UINTN aligned = ALIGN_UP((UINTN)length, 8);

	if (!state || !hob || !state->cache_scratch ||
	    length < sizeof(EFI_HOB_GUID_TYPE) || aligned != aligned_length ||
	    state->cache_chunk_count >= GRANTLEY_CACHE_MAX_CHUNKS)
		return false;
	if (state->cache_chunk_count) {
		UINTN n = state->cache_chunk_count;

		if (!export_chunk_valid(state, n - 1, true) ||
		    state->cache_chunk[n - 1].payload != GRANTLEY_CACHE_CHUNK)
			return false;
	}
	if (!relocate_hob_list(state))
		return false;
	if (!append_hob(state, EFI_HOB_TYPE_GUID_EXTENSION, aligned_length,
			&new_hob))
		return false;

	const UINTN n = state->cache_chunk_count;
	state->cache_chunk[n].hob = new_hob;
	state->cache_chunk[n].payload = length - sizeof(EFI_HOB_GUID_TYPE);
	state->cache_chunk_count++;
	state->cache_scratch_used = state->hob_allocated;
	*hob = new_hob;
	return true;
}

/* Concatenate the captured export chunks and stash them in RW_MRC_CACHE. */
void grantley_training_cache_save(struct grantley_uncore_state *state)
{
	UINTN total = 0;

	if (!state || !state->cache_scratch || !state->cache_chunk_count)
		return;
	if (!state->cache_hob_relocated ||
	    state->cache_scratch_cap < GRANTLEY_CACHE_PACK_SIZE) {
		printk(BIOS_ERR, "Grantley: training export not staged safely\n");
		return;
	}

	for (UINTN i = 0; i < state->cache_chunk_count; i++) {
		const EFI_HOB_GUID_TYPE *g;
		UINTN payload;

		if (!export_chunk_valid(state, i, true)) {
			printk(BIOS_ERR, "Grantley: invalid training export HOB\n");
			return;
		}
		g = state->cache_chunk[i].hob;
		payload = state->cache_chunk[i].payload;
		if (payload > GRANTLEY_CACHE_PACK_SIZE - total) {
			printk(BIOS_ERR, "Grantley: training export too large\n");
			return;
		}
		memcpy(state->cache_scratch + total,
		       (const uint8_t *)g + sizeof(EFI_HOB_GUID_TYPE), payload);
		total += payload;
	}

	if (!total)
		return;

	if (mrc_cache_stash_data(MRC_TRAINING_DATA, GRANTLEY_MRC_CACHE_VERSION,
				 state->cache_scratch, total))
		printk(BIOS_ERR, "Grantley: failed to stash %llu training bytes\n",
		       (unsigned long long)total);
	else
		printk(BIOS_INFO, "Grantley: cached %llu training bytes\n",
		       (unsigned long long)total);
}

static int grantley_memoryconfig_index(const CHAR16 *name)
{
	static const char prefix[] = "MemoryConfig";

	if (!name)
		return -1;
	for (size_t i = 0; i < sizeof(prefix) - 1; i++)
		if (name[i] != (CHAR16)prefix[i])
			return -1;
	if (name[sizeof(prefix) - 1] < '0' || name[sizeof(prefix) - 1] > '9' ||
	    name[sizeof(prefix)] != 0)
		return -1;
	return name[sizeof(prefix) - 1] - '0';
}

/*
 * Wrap raw bytes in a valid EFI-compressed stream with no back references: a
 * single block where all 256 literals share an 8-bit code, so each literal is
 * emitted as its own byte. The module's decompressor restores the bytes
 * unchanged (verified against the board blob).
 */
struct bit_writer {
	uint8_t *out;
	UINTN pos;
	uint8_t acc;
	int nbits;
};

/* Append the low 'bits' bits of 'val', most significant first. */
static void put_bits(struct bit_writer *w, uint32_t val, int bits)
{
	while (bits--) {
		w->acc = (w->acc << 1) | ((val >> bits) & 1);
		if (++w->nbits == 8) {
			w->out[w->pos++] = w->acc;
			w->acc = 0;
			w->nbits = 0;
		}
	}
}

/* The EFI block-size field is 16 bits, so a part cannot exceed 65535 bytes. */
static UINTN grantley_efi_store(const uint8_t *src, UINTN len, uint8_t *dst)
{
	struct bit_writer w = { .out = dst + 8 };

	if (len > 0xffffU)
		return 0;

	put_bits(&w, (uint32_t)len, 16);	/* block size, in symbols */
	put_bits(&w, 0, 5);	/* extra set: one implied code length */
	put_bits(&w, 10, 5);
	put_bits(&w, 256, 9);	/* char&length set: 256 literals, length 8 */
	put_bits(&w, 0, 4);	/* position set: unused */
	put_bits(&w, 0, 4);
	for (UINTN i = 0; i < len; i++)
		put_bits(&w, src[i], 8);
	if (w.nbits)
		put_bits(&w, 0, 8 - w.nbits);

	write_le32(dst, w.pos);		/* compressed size */
	write_le32(dst + 4, len);	/* original size */
	return w.pos + 8;
}

/* Minimum output for grantley_efi_store(): 8-byte header plus 43 stream bits. */
static UINTN grantley_store_size(UINTN len)
{
	return 8 + (43 + 8 * len + 7) / 8;
}

EFI_STATUS grantley_training_cache_get(struct grantley_uncore_state *state,
				       const CHAR16 *name, const EFI_GUID *guid,
				       UINTN *data_size, void *data)
{
	int index;

	if (!state || !guid || !data_size)
		return EFI_INVALID_PARAMETER;
	index = grantley_memoryconfig_index(name);
	if (index < 0 || memcmp(guid, &grantley_memcfg_guid, sizeof(EFI_GUID)))
		return EFI_NOT_FOUND;

	if (!state->cache_loaded) {
		size_t size = 0;
		state->cache_data = mrc_cache_current_mmap_leak(
			MRC_TRAINING_DATA, GRANTLEY_MRC_CACHE_VERSION, &size);
		state->cache_total = state->cache_data ? size : 0;
		state->cache_loaded = true;
	}
	if (!state->cache_data || !state->cache_total)
		return EFI_NOT_FOUND;

	/*
	 * The module reads the parts in order until it has the whole export, and
	 * the variable name carries a single digit, so split into ten parts.
	 */
	UINTN part = DIV_ROUND_UP(state->cache_total, 10);
	if (!part || part > 0xffffU)
		return EFI_NOT_FOUND;
	UINTN offset = (UINTN)index * part;
	if (offset >= state->cache_total)
		return EFI_NOT_FOUND;

	UINTN chunk = MIN(state->cache_total - offset, part);
	UINTN needed = grantley_store_size(chunk);

	if (!data || *data_size < needed) {
		/*
		 * The module takes a pool buffer for every part and never frees
		 * it; the previous part is already decompressed when the next
		 * size is queried, so all parts share one pool slot. Only accept
		 * the next part in order, otherwise retrain instead of aliasing
		 * a buffer the module still owns.
		 */
		if (index != state->cache_next_part)
			return EFI_NOT_FOUND;
		if (!index) {
			if (!state->cache_part_requested)
				state->cache_pool_mark = state->pool_allocated;
		} else {
			state->pool_allocated = state->cache_pool_mark;
		}
		state->cache_part_requested = true;
		state->cache_queried_part = index;
		*data_size = needed;
		return EFI_BUFFER_TOO_SMALL;
	}

	if (index != state->cache_next_part)
		return EFI_NOT_FOUND;
	if (index > 0 && (!state->cache_part_requested ||
			  state->cache_queried_part != index))
		return EFI_NOT_FOUND;
	if (!index && !state->cache_part_requested)
		state->cache_pool_mark = state->pool_allocated;
	if (!grantley_efi_store(state->cache_data + offset, chunk, data))
		return EFI_DEVICE_ERROR;
	*data_size = needed;
	state->cache_part_requested = false;
	state->cache_next_part = index + 1;
	if (!index)
		printk(BIOS_DEBUG, "Grantley: serving %zu cached training bytes\n",
		       state->cache_total);
	return EFI_SUCCESS;
}
