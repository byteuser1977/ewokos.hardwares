/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * ELF32 part of qcom_mdt_load() for the SC8280XP Venus/Iris image.
 * qcvss8280.mbn is an Xtensa ELF with a non-PT_LOAD hash header and one
 * relocatable (BIT(27)) load window below 0x0f500000.
 */
#include "vpu_fw.h"

#include "vpu_os.h"
#include <string.h>

#define ELF32_PHDR_SIZE  32U
#define PT_LOAD          1U
#define MDT_TYPE_MASK    0x07000000U
#define MDT_TYPE_HASH    0x02000000U
#define MDT_RELOCATABLE  0x08000000U
#define EM_XTENSA        94U

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int loadable(const uint8_t *ph, uint32_t *off, uint32_t *pa,
		    uint32_t *filesz, uint32_t *memsz, uint32_t *flags)
{
	*off = le32(ph + 4);
	*pa = le32(ph + 12);
	*filesz = le32(ph + 16);
	*memsz = le32(ph + 20);
	*flags = le32(ph + 24);
	return le32(ph) == PT_LOAD && *memsz != 0 &&
	       (*flags & MDT_TYPE_MASK) != MDT_TYPE_HASH;
}

int vpu_fw_parse(const uint8_t *image, uint32_t bytes, struct vpu_fw_info *out)
{
	uint32_t phoff, phnum, phentsize, i;
	uint32_t min = 0xffffffffU, max = 0;
	uint32_t hash = 0, loads = 0;
	uint32_t first_phdr_filesz;

	if (image == NULL || out == NULL || bytes < 52 ||
	    bytes > 8U * 1024U * 1024U || memcmp(image, "\177ELF", 4) ||
	    image[4] != 1 || image[5] != 1 || image[6] != 1 ||
	    le16(image + 18) != EM_XTENSA)
		return -1;
	phoff = le32(image + 28);
	phentsize = le16(image + 42);
	phnum = le16(image + 44);
	if (phentsize != ELF32_PHDR_SIZE || phnum < 2 || phnum > 64 ||
	    phoff < 52 || phoff > bytes ||
	    phnum > (bytes - phoff) / ELF32_PHDR_SIZE)
		return -1;
	if (le16(image + 40) != 52)
		return -1;
	if (le16(image + 48) && le16(image + 46) != 40)
		return -1;
	first_phdr_filesz = le32(image + phoff + 16);
	if (first_phdr_filesz < phoff + phnum * ELF32_PHDR_SIZE ||
	    first_phdr_filesz > bytes)
		return -1;

	memset(out, 0, sizeof(*out));
	for (i = 0; i < phnum; i++) {
		const uint8_t *ph = image + phoff + i * ELF32_PHDR_SIZE;
		uint32_t flags = le32(ph + 24);
		uint32_t off, pa, filesz, memsz;

		if ((flags & MDT_TYPE_MASK) == MDT_TYPE_HASH) {
			uint32_t hoff = le32(ph + 4), hlen = le32(ph + 16);

			if (hash || hlen == 0 || hoff > bytes ||
			    hlen > bytes - hoff)
				return -1;
			hash = i;
			out->hash_offset = hoff;
			out->hash_bytes = hlen;
			continue;
		}
		if (!loadable(ph, &off, &pa, &filesz, &memsz, &flags))
			continue;
		if (filesz > memsz || (filesz && (off > bytes ||
						   filesz > bytes - off)))
			return -1;
		if (flags & MDT_RELOCATABLE)
			out->relocate = 1;
		if (pa < min)
			min = pa;
		if ((uint64_t)pa + memsz > max)
			max = (uint32_t)((pa + memsz + 4095ULL) & ~4095ULL);
		loads++;
	}
	if (!hash || !loads || min == 0xffffffffU || max <= min ||
	    max - min > 0x01000000U)
		return -1;
	out->min_address = min;
	out->max_address = max;
	out->span = max - min;
	out->header_bytes = first_phdr_filesz;
	out->phoff = phoff;
	out->phnum = phnum;
	return 0;
}

int vpu_fw_metadata(uint8_t *dst, const uint8_t *image, uint32_t bytes,
		    const struct vpu_fw_info *info)
{
	if (dst == NULL || image == NULL || info == NULL ||
	    info->header_bytes > bytes || info->hash_offset > bytes ||
	    info->hash_bytes > bytes - info->hash_offset)
		return -1;
	memcpy(dst, image, info->header_bytes);
	memcpy(dst + info->header_bytes, image + info->hash_offset,
	       info->hash_bytes);
	return (int)(info->header_bytes + info->hash_bytes);
}

int vpu_fw_stage(volatile uint8_t *dst, const uint8_t *image, uint32_t bytes,
		 const struct vpu_fw_info *info)
{
	uint32_t i;

	if (dst == NULL || image == NULL || info == NULL || !info->relocate)
		return -1;
	for (i = 0; i < info->phnum; i++) {
		const uint8_t *ph = image + info->phoff + i * ELF32_PHDR_SIZE;
		uint32_t off, pa, filesz, memsz, flags;
		uint32_t at;

		if (!loadable(ph, &off, &pa, &filesz, &memsz, &flags))
			continue;
		if (pa < info->min_address)
			return -1;
		at = pa - info->min_address;
		if (at > info->span || memsz > info->span - at ||
		    filesz > memsz || (filesz && (off > bytes ||
						 filesz > bytes - off)))
			return -1;
		for (uint32_t j = 0; j < filesz; j++)
			dst[at + j] = image[off + j];
		for (uint32_t j = filesz; j < memsz; j++)
			dst[at + j] = 0;
	}
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	return 0;
}
