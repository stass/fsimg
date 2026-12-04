/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * Pure codecs between stored UFS bytes and decoded structures. Every
 * integer is little-endian at a fixed offset; the imported structures are
 * containers of named fields and are never laid over the bytes. The caller
 * proves the span before decoding: UFS_SUPER_BYTES for a superblock,
 * UFS_CG_HEADER_BYTES for a group header, the version's inode size for an
 * inode and a whole block for an indirect block.
 */

#include "config.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <strings.h>

#include "crc32c.h"
#include "freebsd/fs.h"
#include "fsimg-endian.h"
#include "ufs.h"

static int16_t	load_s16(const unsigned char *);
static int32_t	load_s32(const unsigned char *);
static int64_t	load_s64(const unsigned char *);
static bool	hash_without(const unsigned char *, size_t, size_t, uint32_t *);
static ufs_stamp_t stamp1(const unsigned char *, size_t, size_t);
static ufs_stamp_t stamp2(const unsigned char *, size_t, size_t);

const size_t ufs_super_struct_bytes = sizeof(struct fs);

/* ufs.h restates facts of the imported fs.h for the files that lack it. */
_Static_assert(UFS_SUPER_BYTES == UFS_SBLOCK_BYTES &&
    UFS_SUPER_AREA_BYTES == SBLOCKSIZE &&
    UFS_SUPER_AT_UFS2 == SBLOCK_UFS2 && UFS_SUPER_AT_UFS1 == SBLOCK_UFS1 &&
    UFS_SUPER_AT_FLOPPY == SBLOCK_FLOPPY,
    "ufs.h superblock constants agree with fs.h");
_Static_assert(UFS_CG_HEADER_BYTES == UFS_CG_BYTES &&
    UFS2_INODE_BYTES == UFS2_DINODE_BYTES &&
    UFS1_INODE_BYTES == UFS1_DINODE_BYTES,
    "ufs.h structure sizes agree with fs.h");
_Static_assert(UFS_SNAPSHOTS_MAX == FSMAXSNAP,
    "ufs.h snapshot count agrees with fs.h");

/*
 * The signed loads reinterpret the stored two's-complement bits. The
 * conversion of a value above the signed maximum is implementation-defined
 * in C11 and is the identity on every host fsimg supports.
 */
static int16_t
load_s16(const unsigned char *p)
{
	return ((int16_t)fsimg_load_le16(p));
}

static int32_t
load_s32(const unsigned char *p)
{
	return ((int32_t)fsimg_load_le32(p));
}

static int64_t
load_s64(const unsigned char *p)
{
	return ((int64_t)fsimg_load_le64(p));
}

/*
 * Decode the 1376 bytes of a superblock into sb, every field from its
 * stored offset. The 128 bytes of in-core pointers are copied as bytes and
 * never interpreted.
 */
void
ufs_super_decode(const unsigned char *raw, struct fs *sb)
{
	bzero(sb, sizeof(*sb));
	sb->fs_firstfield = load_s32(raw + 0);
	sb->fs_unused_1 = load_s32(raw + 4);
	sb->fs_sblkno = load_s32(raw + 8);
	sb->fs_cblkno = load_s32(raw + 12);
	sb->fs_iblkno = load_s32(raw + 16);
	sb->fs_dblkno = load_s32(raw + 20);
	sb->fs_old_cgoffset = load_s32(raw + 24);
	sb->fs_old_cgmask = load_s32(raw + 28);
	sb->fs_old_time = load_s32(raw + 32);
	sb->fs_old_size = load_s32(raw + 36);
	sb->fs_old_dsize = load_s32(raw + 40);
	sb->fs_ncg = fsimg_load_le32(raw + 44);
	sb->fs_bsize = load_s32(raw + 48);
	sb->fs_fsize = load_s32(raw + 52);
	sb->fs_frag = load_s32(raw + 56);
	sb->fs_minfree = load_s32(raw + 60);
	sb->fs_old_rotdelay = load_s32(raw + 64);
	sb->fs_old_rps = load_s32(raw + 68);
	sb->fs_bmask = load_s32(raw + 72);
	sb->fs_fmask = load_s32(raw + 76);
	sb->fs_bshift = load_s32(raw + 80);
	sb->fs_fshift = load_s32(raw + 84);
	sb->fs_maxcontig = load_s32(raw + 88);
	sb->fs_maxbpg = load_s32(raw + 92);
	sb->fs_fragshift = load_s32(raw + 96);
	sb->fs_fsbtodb = load_s32(raw + 100);
	sb->fs_sbsize = load_s32(raw + 104);
	sb->fs_spare1[0] = load_s32(raw + 108);
	sb->fs_spare1[1] = load_s32(raw + 112);
	sb->fs_nindir = load_s32(raw + 116);
	sb->fs_inopb = fsimg_load_le32(raw + 120);
	sb->fs_old_nspf = load_s32(raw + 124);
	sb->fs_optim = load_s32(raw + 128);
	sb->fs_old_npsect = load_s32(raw + 132);
	sb->fs_old_interleave = load_s32(raw + 136);
	sb->fs_old_trackskew = load_s32(raw + 140);
	sb->fs_id[0] = load_s32(raw + 144);
	sb->fs_id[1] = load_s32(raw + 148);
	sb->fs_old_csaddr = load_s32(raw + 152);
	sb->fs_cssize = load_s32(raw + 156);
	sb->fs_cgsize = load_s32(raw + 160);
	sb->fs_spare2 = load_s32(raw + 164);
	sb->fs_old_nsect = load_s32(raw + 168);
	sb->fs_old_spc = load_s32(raw + 172);
	sb->fs_old_ncyl = load_s32(raw + 176);
	sb->fs_old_cpg = load_s32(raw + 180);
	sb->fs_ipg = fsimg_load_le32(raw + 184);
	sb->fs_fpg = load_s32(raw + 188);
	sb->fs_old_cstotal.cs_ndir = load_s32(raw + 192);
	sb->fs_old_cstotal.cs_nbfree = load_s32(raw + 196);
	sb->fs_old_cstotal.cs_nifree = load_s32(raw + 200);
	sb->fs_old_cstotal.cs_nffree = load_s32(raw + 204);
	sb->fs_fmod = (int8_t)raw[208];
	sb->fs_clean = (int8_t)raw[209];
	sb->fs_ronly = (int8_t)raw[210];
	sb->fs_old_flags = raw[211];
	bcopy(raw + 212, sb->fs_fsmnt, MAXMNTLEN);
	bcopy(raw + 680, sb->fs_volname, MAXVOLLEN);
	sb->fs_swuid = fsimg_load_le64(raw + 712);
	sb->fs_pad = load_s32(raw + 720);
	sb->fs_cgrotor = load_s32(raw + 724);
	bcopy(raw + 728, sb->fs_incore, FS_INCORE_BYTES);
	sb->fs_old_cpc = load_s32(raw + 856);
	sb->fs_maxbsize = load_s32(raw + 860);
	sb->fs_unrefs = load_s64(raw + 864);
	sb->fs_providersize = load_s64(raw + 872);
	sb->fs_metaspace = load_s64(raw + 880);
	sb->fs_save_maxfilesize = fsimg_load_le64(raw + 888);
	for (size_t i = 0; i < 12; i++)
		sb->fs_sparecon64[i] = load_s64(raw + 896 + 8 * i);
	sb->fs_sblockactualloc = load_s64(raw + 992);
	sb->fs_sblockloc = load_s64(raw + 1000);
	sb->fs_cstotal.cs_ndir = load_s64(raw + 1008);
	sb->fs_cstotal.cs_nbfree = load_s64(raw + 1016);
	sb->fs_cstotal.cs_nifree = load_s64(raw + 1024);
	sb->fs_cstotal.cs_nffree = load_s64(raw + 1032);
	sb->fs_cstotal.cs_numclusters = load_s64(raw + 1040);
	for (size_t i = 0; i < 3; i++)
		sb->fs_cstotal.cs_spare[i] = load_s64(raw + 1048 + 8 * i);
	sb->fs_time = load_s64(raw + 1072);
	sb->fs_size = load_s64(raw + 1080);
	sb->fs_dsize = load_s64(raw + 1088);
	sb->fs_csaddr = load_s64(raw + 1096);
	sb->fs_pendingblocks = load_s64(raw + 1104);
	sb->fs_pendinginodes = fsimg_load_le32(raw + 1112);
	for (size_t i = 0; i < FSMAXSNAP; i++)
		sb->fs_snapinum[i] = fsimg_load_le32(raw + 1116 + 4 * i);
	sb->fs_avgfilesize = fsimg_load_le32(raw + 1196);
	sb->fs_avgfpdir = fsimg_load_le32(raw + 1200);
	sb->fs_available_spare = fsimg_load_le32(raw + 1204);
	sb->fs_mtime = load_s64(raw + 1208);
	sb->fs_sujfree = load_s32(raw + 1216);
	for (size_t i = 0; i < 21; i++)
		sb->fs_sparecon32[i] = load_s32(raw + 1220 + 4 * i);
	sb->fs_ckhash = fsimg_load_le32(raw + 1304);
	sb->fs_metackhash = fsimg_load_le32(raw + 1308);
	sb->fs_flags = load_s32(raw + 1312);
	sb->fs_contigsumsize = load_s32(raw + 1316);
	sb->fs_maxsymlinklen = load_s32(raw + 1320);
	sb->fs_old_inodefmt = load_s32(raw + 1324);
	sb->fs_maxfilesize = fsimg_load_le64(raw + 1328);
	sb->fs_qbmask = load_s64(raw + 1336);
	sb->fs_qfmask = load_s64(raw + 1344);
	sb->fs_state = load_s32(raw + 1352);
	sb->fs_old_postblformat = load_s32(raw + 1356);
	sb->fs_old_nrpos = load_s32(raw + 1360);
	sb->fs_spare5[0] = load_s32(raw + 1364);
	sb->fs_spare5[1] = load_s32(raw + 1368);
	sb->fs_magic = load_s32(raw + 1372);
}

/*
 * Encode sb into the 1376 bytes at raw, every byte from a field of sb: the
 * inverse of ufs_super_decode(), so a superblock that decodes to sb encodes
 * back to the same bytes.
 */
void
ufs_super_encode(const struct fs *sb, unsigned char *raw)
{
	bzero(raw, UFS_SUPER_BYTES);
	fsimg_store_le32(raw + 0, (uint32_t)sb->fs_firstfield);
	fsimg_store_le32(raw + 4, (uint32_t)sb->fs_unused_1);
	fsimg_store_le32(raw + 8, (uint32_t)sb->fs_sblkno);
	fsimg_store_le32(raw + 12, (uint32_t)sb->fs_cblkno);
	fsimg_store_le32(raw + 16, (uint32_t)sb->fs_iblkno);
	fsimg_store_le32(raw + 20, (uint32_t)sb->fs_dblkno);
	fsimg_store_le32(raw + 24, (uint32_t)sb->fs_old_cgoffset);
	fsimg_store_le32(raw + 28, (uint32_t)sb->fs_old_cgmask);
	fsimg_store_le32(raw + 32, (uint32_t)sb->fs_old_time);
	fsimg_store_le32(raw + 36, (uint32_t)sb->fs_old_size);
	fsimg_store_le32(raw + 40, (uint32_t)sb->fs_old_dsize);
	fsimg_store_le32(raw + 44, (uint32_t)sb->fs_ncg);
	fsimg_store_le32(raw + 48, (uint32_t)sb->fs_bsize);
	fsimg_store_le32(raw + 52, (uint32_t)sb->fs_fsize);
	fsimg_store_le32(raw + 56, (uint32_t)sb->fs_frag);
	fsimg_store_le32(raw + 60, (uint32_t)sb->fs_minfree);
	fsimg_store_le32(raw + 64, (uint32_t)sb->fs_old_rotdelay);
	fsimg_store_le32(raw + 68, (uint32_t)sb->fs_old_rps);
	fsimg_store_le32(raw + 72, (uint32_t)sb->fs_bmask);
	fsimg_store_le32(raw + 76, (uint32_t)sb->fs_fmask);
	fsimg_store_le32(raw + 80, (uint32_t)sb->fs_bshift);
	fsimg_store_le32(raw + 84, (uint32_t)sb->fs_fshift);
	fsimg_store_le32(raw + 88, (uint32_t)sb->fs_maxcontig);
	fsimg_store_le32(raw + 92, (uint32_t)sb->fs_maxbpg);
	fsimg_store_le32(raw + 96, (uint32_t)sb->fs_fragshift);
	fsimg_store_le32(raw + 100, (uint32_t)sb->fs_fsbtodb);
	fsimg_store_le32(raw + 104, (uint32_t)sb->fs_sbsize);
	fsimg_store_le32(raw + 108, (uint32_t)sb->fs_spare1[0]);
	fsimg_store_le32(raw + 112, (uint32_t)sb->fs_spare1[1]);
	fsimg_store_le32(raw + 116, (uint32_t)sb->fs_nindir);
	fsimg_store_le32(raw + 120, (uint32_t)sb->fs_inopb);
	fsimg_store_le32(raw + 124, (uint32_t)sb->fs_old_nspf);
	fsimg_store_le32(raw + 128, (uint32_t)sb->fs_optim);
	fsimg_store_le32(raw + 132, (uint32_t)sb->fs_old_npsect);
	fsimg_store_le32(raw + 136, (uint32_t)sb->fs_old_interleave);
	fsimg_store_le32(raw + 140, (uint32_t)sb->fs_old_trackskew);
	fsimg_store_le32(raw + 144, (uint32_t)sb->fs_id[0]);
	fsimg_store_le32(raw + 148, (uint32_t)sb->fs_id[1]);
	fsimg_store_le32(raw + 152, (uint32_t)sb->fs_old_csaddr);
	fsimg_store_le32(raw + 156, (uint32_t)sb->fs_cssize);
	fsimg_store_le32(raw + 160, (uint32_t)sb->fs_cgsize);
	fsimg_store_le32(raw + 164, (uint32_t)sb->fs_spare2);
	fsimg_store_le32(raw + 168, (uint32_t)sb->fs_old_nsect);
	fsimg_store_le32(raw + 172, (uint32_t)sb->fs_old_spc);
	fsimg_store_le32(raw + 176, (uint32_t)sb->fs_old_ncyl);
	fsimg_store_le32(raw + 180, (uint32_t)sb->fs_old_cpg);
	fsimg_store_le32(raw + 184, (uint32_t)sb->fs_ipg);
	fsimg_store_le32(raw + 188, (uint32_t)sb->fs_fpg);
	fsimg_store_le32(raw + 192, (uint32_t)sb->fs_old_cstotal.cs_ndir);
	fsimg_store_le32(raw + 196, (uint32_t)sb->fs_old_cstotal.cs_nbfree);
	fsimg_store_le32(raw + 200, (uint32_t)sb->fs_old_cstotal.cs_nifree);
	fsimg_store_le32(raw + 204, (uint32_t)sb->fs_old_cstotal.cs_nffree);
	raw[208] = (unsigned char)sb->fs_fmod;
	raw[209] = (unsigned char)sb->fs_clean;
	raw[210] = (unsigned char)sb->fs_ronly;
	raw[211] = (unsigned char)sb->fs_old_flags;
	bcopy(sb->fs_fsmnt, raw + 212, MAXMNTLEN);
	bcopy(sb->fs_volname, raw + 680, MAXVOLLEN);
	fsimg_store_le64(raw + 712, (uint64_t)sb->fs_swuid);
	fsimg_store_le32(raw + 720, (uint32_t)sb->fs_pad);
	fsimg_store_le32(raw + 724, (uint32_t)sb->fs_cgrotor);
	bcopy(sb->fs_incore, raw + 728, FS_INCORE_BYTES);
	fsimg_store_le32(raw + 856, (uint32_t)sb->fs_old_cpc);
	fsimg_store_le32(raw + 860, (uint32_t)sb->fs_maxbsize);
	fsimg_store_le64(raw + 864, (uint64_t)sb->fs_unrefs);
	fsimg_store_le64(raw + 872, (uint64_t)sb->fs_providersize);
	fsimg_store_le64(raw + 880, (uint64_t)sb->fs_metaspace);
	fsimg_store_le64(raw + 888, (uint64_t)sb->fs_save_maxfilesize);
	for (size_t i = 0; i < 12; i++)
		fsimg_store_le64(raw + 896 + 8 * i, (uint64_t)sb->fs_sparecon64[i]);
	fsimg_store_le64(raw + 992, (uint64_t)sb->fs_sblockactualloc);
	fsimg_store_le64(raw + 1000, (uint64_t)sb->fs_sblockloc);
	fsimg_store_le64(raw + 1008, (uint64_t)sb->fs_cstotal.cs_ndir);
	fsimg_store_le64(raw + 1016, (uint64_t)sb->fs_cstotal.cs_nbfree);
	fsimg_store_le64(raw + 1024, (uint64_t)sb->fs_cstotal.cs_nifree);
	fsimg_store_le64(raw + 1032, (uint64_t)sb->fs_cstotal.cs_nffree);
	fsimg_store_le64(raw + 1040, (uint64_t)sb->fs_cstotal.cs_numclusters);
	for (size_t i = 0; i < 3; i++)
		fsimg_store_le64(raw + 1048 + 8 * i, (uint64_t)sb->fs_cstotal.cs_spare[i]);
	fsimg_store_le64(raw + 1072, (uint64_t)sb->fs_time);
	fsimg_store_le64(raw + 1080, (uint64_t)sb->fs_size);
	fsimg_store_le64(raw + 1088, (uint64_t)sb->fs_dsize);
	fsimg_store_le64(raw + 1096, (uint64_t)sb->fs_csaddr);
	fsimg_store_le64(raw + 1104, (uint64_t)sb->fs_pendingblocks);
	fsimg_store_le32(raw + 1112, (uint32_t)sb->fs_pendinginodes);
	for (size_t i = 0; i < FSMAXSNAP; i++)
		fsimg_store_le32(raw + 1116 + 4 * i, (uint32_t)sb->fs_snapinum[i]);
	fsimg_store_le32(raw + 1196, (uint32_t)sb->fs_avgfilesize);
	fsimg_store_le32(raw + 1200, (uint32_t)sb->fs_avgfpdir);
	fsimg_store_le32(raw + 1204, (uint32_t)sb->fs_available_spare);
	fsimg_store_le64(raw + 1208, (uint64_t)sb->fs_mtime);
	fsimg_store_le32(raw + 1216, (uint32_t)sb->fs_sujfree);
	for (size_t i = 0; i < 21; i++)
		fsimg_store_le32(raw + 1220 + 4 * i, (uint32_t)sb->fs_sparecon32[i]);
	fsimg_store_le32(raw + 1304, (uint32_t)sb->fs_ckhash);
	fsimg_store_le32(raw + 1308, (uint32_t)sb->fs_metackhash);
	fsimg_store_le32(raw + 1312, (uint32_t)sb->fs_flags);
	fsimg_store_le32(raw + 1316, (uint32_t)sb->fs_contigsumsize);
	fsimg_store_le32(raw + 1320, (uint32_t)sb->fs_maxsymlinklen);
	fsimg_store_le32(raw + 1324, (uint32_t)sb->fs_old_inodefmt);
	fsimg_store_le64(raw + 1328, (uint64_t)sb->fs_maxfilesize);
	fsimg_store_le64(raw + 1336, (uint64_t)sb->fs_qbmask);
	fsimg_store_le64(raw + 1344, (uint64_t)sb->fs_qfmask);
	fsimg_store_le32(raw + 1352, (uint32_t)sb->fs_state);
	fsimg_store_le32(raw + 1356, (uint32_t)sb->fs_old_postblformat);
	fsimg_store_le32(raw + 1360, (uint32_t)sb->fs_old_nrpos);
	fsimg_store_le32(raw + 1364, (uint32_t)sb->fs_spare5[0]);
	fsimg_store_le32(raw + 1368, (uint32_t)sb->fs_spare5[1]);
	fsimg_store_le32(raw + 1372, (uint32_t)sb->fs_magic);
}

/* Decode the 168-byte header of a cylinder group block into cg. */
void
ufs_cg_decode(const unsigned char *raw, struct cg *cg)
{
	bzero(cg, sizeof(*cg));
	cg->cg_firstfield = load_s32(raw + 0);
	cg->cg_magic = load_s32(raw + 4);
	cg->cg_old_time = load_s32(raw + 8);
	cg->cg_cgx = fsimg_load_le32(raw + 12);
	cg->cg_old_ncyl = load_s16(raw + 16);
	cg->cg_old_niblk = load_s16(raw + 18);
	cg->cg_ndblk = fsimg_load_le32(raw + 20);
	cg->cg_cs.cs_ndir = load_s32(raw + 24);
	cg->cg_cs.cs_nbfree = load_s32(raw + 28);
	cg->cg_cs.cs_nifree = load_s32(raw + 32);
	cg->cg_cs.cs_nffree = load_s32(raw + 36);
	cg->cg_rotor = fsimg_load_le32(raw + 40);
	cg->cg_frotor = fsimg_load_le32(raw + 44);
	cg->cg_irotor = fsimg_load_le32(raw + 48);
	for (size_t i = 0; i < MAXFRAG; i++)
		cg->cg_frsum[i] = fsimg_load_le32(raw + 52 + 4 * i);
	cg->cg_old_btotoff = load_s32(raw + 84);
	cg->cg_old_boff = load_s32(raw + 88);
	cg->cg_iusedoff = fsimg_load_le32(raw + 92);
	cg->cg_freeoff = fsimg_load_le32(raw + 96);
	cg->cg_nextfreeoff = fsimg_load_le32(raw + 100);
	cg->cg_clustersumoff = fsimg_load_le32(raw + 104);
	cg->cg_clusteroff = fsimg_load_le32(raw + 108);
	cg->cg_nclusterblks = fsimg_load_le32(raw + 112);
	cg->cg_niblk = fsimg_load_le32(raw + 116);
	cg->cg_initediblk = fsimg_load_le32(raw + 120);
	cg->cg_unrefs = fsimg_load_le32(raw + 124);
	cg->cg_sparecon32[0] = load_s32(raw + 128);
	cg->cg_ckhash = fsimg_load_le32(raw + 132);
	cg->cg_time = load_s64(raw + 136);
	for (size_t i = 0; i < 3; i++)
		cg->cg_sparecon64[i] = load_s64(raw + 144 + 8 * i);
}

/*
 * Encode cg into the 168-byte header at raw, every byte from a field of
 * cg: the inverse of ufs_cg_decode(), so a header that decodes to cg
 * encodes back to the same bytes.
 */
void
ufs_cg_encode(const struct cg *cg, unsigned char *raw)
{
	fsimg_store_le32(raw + 0, (uint32_t)cg->cg_firstfield);
	fsimg_store_le32(raw + 4, (uint32_t)cg->cg_magic);
	fsimg_store_le32(raw + 8, (uint32_t)cg->cg_old_time);
	fsimg_store_le32(raw + 12, cg->cg_cgx);
	fsimg_store_le16(raw + 16, (uint16_t)cg->cg_old_ncyl);
	fsimg_store_le16(raw + 18, (uint16_t)cg->cg_old_niblk);
	fsimg_store_le32(raw + 20, cg->cg_ndblk);
	fsimg_store_le32(raw + 24, (uint32_t)cg->cg_cs.cs_ndir);
	fsimg_store_le32(raw + 28, (uint32_t)cg->cg_cs.cs_nbfree);
	fsimg_store_le32(raw + 32, (uint32_t)cg->cg_cs.cs_nifree);
	fsimg_store_le32(raw + 36, (uint32_t)cg->cg_cs.cs_nffree);
	fsimg_store_le32(raw + 40, cg->cg_rotor);
	fsimg_store_le32(raw + 44, cg->cg_frotor);
	fsimg_store_le32(raw + 48, cg->cg_irotor);
	for (size_t i = 0; i < MAXFRAG; i++)
		fsimg_store_le32(raw + 52 + 4 * i, cg->cg_frsum[i]);
	fsimg_store_le32(raw + 84, (uint32_t)cg->cg_old_btotoff);
	fsimg_store_le32(raw + 88, (uint32_t)cg->cg_old_boff);
	fsimg_store_le32(raw + 92, cg->cg_iusedoff);
	fsimg_store_le32(raw + 96, cg->cg_freeoff);
	fsimg_store_le32(raw + 100, cg->cg_nextfreeoff);
	fsimg_store_le32(raw + 104, cg->cg_clustersumoff);
	fsimg_store_le32(raw + 108, cg->cg_clusteroff);
	fsimg_store_le32(raw + 112, cg->cg_nclusterblks);
	fsimg_store_le32(raw + 116, cg->cg_niblk);
	fsimg_store_le32(raw + 120, cg->cg_initediblk);
	fsimg_store_le32(raw + 124, cg->cg_unrefs);
	fsimg_store_le32(raw + 128, (uint32_t)cg->cg_sparecon32[0]);
	fsimg_store_le32(raw + 132, cg->cg_ckhash);
	fsimg_store_le64(raw + 136, (uint64_t)cg->cg_time);
	for (size_t i = 0; i < 3; i++)
		fsimg_store_le64(raw + 144 + 8 * i,
		    (uint64_t)cg->cg_sparecon64[i]);
}

/*
 * The CRC-32C every UFS check hash is: the register seeded with all ones
 * over the first length bytes, the four bytes of the stored hash at
 * field taken as zero, and no final complement. False when length does
 * not cover the field, so no caller can hash a span shorter than its
 * structure.
 */
static bool
hash_without(const unsigned char *bytes, size_t length, size_t field,
    uint32_t *out)
{
	static const unsigned char zero[4];
	uint32_t crc;

	if (length < field + sizeof(zero))
		return (false);
	crc = fsimg_crc32c_update(FSIMG_CRC32C_SEED, bytes, field);
	crc = fsimg_crc32c_update(crc, zero, sizeof(zero));
	*out = fsimg_crc32c_update(crc, bytes + field + sizeof(zero),
	    length - field - sizeof(zero));
	return (true);
}

/* The superblock hash over its first sbsize bytes. */
bool
ufs_super_hash(const unsigned char *bytes, size_t sbsize, uint32_t *out)
{
	return (hash_without(bytes, sbsize, UFS_SUPER_CKHASH_OFFSET, out));
}

/* The group header hash over its first cgsize bytes. */
bool
ufs_cg_hash(const unsigned char *bytes, size_t cgsize, uint32_t *out)
{
	return (hash_without(bytes, cgsize, UFS_CG_CKHASH_OFFSET, out));
}

/* The hash of one UFS2 inode, the first UFS2_INODE_BYTES of bytes. */
bool
ufs_inode_hash(const unsigned char *bytes, uint32_t *out)
{
	return (hash_without(bytes, UFS2_INODE_BYTES, UFS2_INODE_CKHASH_OFFSET,
	    out));
}

/* Where each version keeps its inode's fifteen pointer words. */
#define	UFS2_POINTERS_OFFSET	112u
#define	UFS1_POINTERS_OFFSET	40u

static ufs_stamp_t
stamp2(const unsigned char *raw, size_t sec, size_t nsec)
{
	return ((ufs_stamp_t){ .sec = load_s64(raw + sec),
	    .nsec = load_s32(raw + nsec) });
}

/* A UFS1 second count is unsigned 32-bit: 1970 to 2106. */
static ufs_stamp_t
stamp1(const unsigned char *raw, size_t sec, size_t nsec)
{
	return ((ufs_stamp_t){ .sec = (int64_t)fsimg_load_le32(raw + sec),
	    .nsec = load_s32(raw + nsec) });
}

/*
 * Decode the stored fields of one inode, UFS2_INODE_BYTES or
 * UFS1_INODE_BYTES of raw, into out: everything but the pointer area,
 * which ufs_inode_area_decode() fills once the form is chosen. number,
 * kind and form are the caller's and are left zero.
 */
void
ufs_inode_decode(ufs_version_t version, const unsigned char *raw,
    ufs_inode_t *out)
{
	bzero(out, sizeof(*out));
	out->mode = fsimg_load_le16(raw);
	out->nlink = fsimg_load_le16(raw + 2);
	if (version == UFS_VERSION_2) {
		out->uid = fsimg_load_le32(raw + 4);
		out->gid = fsimg_load_le32(raw + 8);
		out->size = fsimg_load_le64(raw + 16);
		out->blocks = fsimg_load_le64(raw + 24);
		out->accessed = stamp2(raw, 32, 68);
		out->modified = stamp2(raw, 40, 64);
		out->changed = stamp2(raw, 48, 72);
		out->created = stamp2(raw, 56, 76);
		out->has_created = true;
		out->flags = fsimg_load_le32(raw + 88);
		out->ext_size = fsimg_load_le32(raw + 92);
		out->ext_addr[0] = load_s64(raw + 96);
		out->ext_addr[1] = load_s64(raw + 104);
	} else {
		out->size = fsimg_load_le64(raw + 8);
		out->accessed = stamp1(raw, 16, 20);
		out->modified = stamp1(raw, 24, 28);
		out->changed = stamp1(raw, 32, 36);
		out->flags = fsimg_load_le32(raw + 100);
		out->blocks = fsimg_load_le32(raw + 104);
		out->uid = fsimg_load_le32(raw + 112);
		out->gid = fsimg_load_le32(raw + 116);
	}
}

/*
 * Fill out->area from raw's pointer words in the form out->form names: the
 * fifteen words as 64-bit addresses, a UFS1 word widened with its sign so
 * that a negative pointer stays negative; the first out->size bytes of the
 * area as an inline target, which the caller has bounded by the version's
 * area; or the first word as a device number, a UFS1 word read unsigned.
 */
void
ufs_inode_area_decode(ufs_version_t version, const unsigned char *raw,
    ufs_inode_t *out)
{
	const unsigned char *words = raw + (version == UFS_VERSION_2 ?
	    UFS2_POINTERS_OFFSET : UFS1_POINTERS_OFFSET);

	switch (out->form) {
	case UFS_FORM_BLOCKS:
	case UFS_FORM_SNAPSHOT:
		for (uint32_t i = 0; i < UFS_INODE_POINTERS; i++)
			out->area.addr[i] = ufs_pointer_load(version, words, i);
		break;
	case UFS_FORM_INLINE:
		bcopy(words, out->area.target, (size_t)out->size);
		break;
	case UFS_FORM_DEVICE:
		out->area.device = version == UFS_VERSION_2 ?
		    fsimg_load_le64(words) : fsimg_load_le32(words);
		break;
	case UFS_FORM_NONE:
		break;
	}
}

/*
 * Pointer slot of an array of block pointers, the inode's or an indirect
 * block's: 8 bytes on UFS2, 4 on UFS1, widened with its sign.
 */
int64_t
ufs_pointer_load(ufs_version_t version, const unsigned char *array,
    uint32_t slot)
{
	if (version == UFS_VERSION_2)
		return (load_s64(array + (size_t)slot * 8));
	return ((int64_t)load_s32(array + (size_t)slot * 4));
}
