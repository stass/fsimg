/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * Cylinder groups. The offsets of a group header's maps are not free
 * values: they follow from the superblock, and ufs_group_layout() derives
 * them once, at open, through the imported initcg() computation, which
 * also bounds them by fs_cgsize. A stored header is then held to that
 * derivation, so no map index computed from a stored offset can leave the
 * header block. ufs_group_derive() builds the header and maps a group
 * must hold from the fragments and inodes in use, as pass 5 of fsck_ffs
 * does, and ufs_group_free_mark() marks a group's free fragments from the
 * sealed claims, which a claim cursor reads from scratch in address order.
 * Neither reads the volume or allocates.
 */

#include "config.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "freebsd/fs.h"
#include "freebsd/import.h"
#include "fsimg-endian.h"
#include "ufs.h"

static bool	offsets_match(const ufs_cg_layout_t *, const struct cg *);
static void	map_set(unsigned char *, uint64_t, uint64_t);

/*
 * Derive the map offsets every group header of sb must carry. sb must have
 * passed the validation. A UFS1 fs_old_cpg outside [1, fs_fpg], or maps
 * that end beyond fs_cgsize, are FSIMG_ECORRUPT.
 */
fsimg_status_t
ufs_group_layout(const struct fs *sb, ufs_cg_layout_t *out,
    const char **what)
{
	struct cg cg = { 0 };
	fsimg_status_t status;

	status = fsimg_ufs_cg_offsets(sb, &cg, what);
	if (status != FSIMG_OK)
		return (status);
	out->btotoff = (uint32_t)cg.cg_old_btotoff;
	out->boff = (uint32_t)cg.cg_old_boff;
	out->iusedoff = cg.cg_iusedoff;
	out->freeoff = cg.cg_freeoff;
	out->nextfreeoff = cg.cg_nextfreeoff;
	out->clustersumoff = cg.cg_clustersumoff;
	out->clusteroff = cg.cg_clusteroff;
	return (FSIMG_OK);
}

/* Whether a stored header's offsets are the derived ones, every one. */
static bool
offsets_match(const ufs_cg_layout_t *layout, const struct cg *cg)
{
	return ((uint32_t)cg->cg_old_btotoff == layout->btotoff &&
	    (uint32_t)cg->cg_old_boff == layout->boff &&
	    cg->cg_iusedoff == layout->iusedoff &&
	    cg->cg_freeoff == layout->freeoff &&
	    cg->cg_nextfreeoff == layout->nextfreeoff &&
	    cg->cg_clustersumoff == layout->clustersumoff &&
	    cg->cg_clusteroff == layout->clusteroff);
}

/*
 * Check the stored header of group c, the first length bytes of its header
 * block, and return its fields. The header must carry the group magic and
 * its own index, match its check hash when ckhash, the volume's
 * ufs_features_t.ckhash, says the volume keeps one, carry the derived map offsets and the group's fragment count, and,
 * on UFS2, an initialized-inode count no greater than fs_ipg. The maps and
 * counts themselves are verification's to reconcile. On UFS1 every inode
 * is initialized, so out->initialized is fs_ipg whatever is stored. *out
 * is written only on success.
 */
fsimg_status_t
ufs_group_check(const ufs_geometry_t *g, uint32_t c,
    const unsigned char *raw, size_t length, uint32_t ckhash, ufs_group_t *out,
    const char **what)
{
	struct cg cg;
	uint32_t crc;

	if (c >= g->ncg) {
		*what = "cylinder group index";
		return (FSIMG_EINVAL);
	}
	if (length < g->cgsize) {
		*what = "cylinder group truncated";
		return (FSIMG_ECORRUPT);
	}
	ufs_cg_decode(raw, &cg);
	if (cg.cg_magic != CG_MAGIC) {
		*what = "cylinder group magic";
		return (FSIMG_ECORRUPT);
	}
	if ((ckhash & UFS_CKHASH_GROUP) != 0 &&
	    (!ufs_cg_hash(raw, g->cgsize, &crc) || crc != cg.cg_ckhash)) {
		*what = "cylinder group check hash";
		return (FSIMG_ECORRUPT);
	}
	if (cg.cg_cgx != c) {
		*what = "cylinder group number";
		return (FSIMG_ECORRUPT);
	}
	if (!offsets_match(&g->cg, &cg)) {
		*what = "cylinder group map offsets";
		return (FSIMG_ECORRUPT);
	}
	if (cg.cg_ndblk != ufs_group_frags(g, c)) {
		*what = "cylinder group fragment count";
		return (FSIMG_ECORRUPT);
	}
	if (g->version == UFS_VERSION_2 && cg.cg_initediblk > g->ipg) {
		*what = "cylinder group initialized inodes";
		return (FSIMG_ECORRUPT);
	}

	out->index = c;
	out->frags = cg.cg_ndblk;
	out->initediblk = cg.cg_initediblk;
	out->initialized = g->version == UFS_VERSION_2 ? cg.cg_initediblk :
	    g->ipg;
	out->ndir = cg.cg_cs.cs_ndir;
	out->nbfree = cg.cg_cs.cs_nbfree;
	out->nifree = cg.cg_cs.cs_nifree;
	out->nffree = cg.cg_cs.cs_nffree;
	return (FSIMG_OK);
}

/*
 * Finish the derived block of group c, cgsize bytes that start as zeros
 * but for the bit of every free fragment of the group in the fragment map
 * at freeoff and of every allocated inode at iusedoff, inodes 0 and 1
 * excepted, which census counts. The
 * deriver marks group 0's two reserved inodes, counts the free blocks,
 * fragments and inodes, the free-run counts and the cluster map and
 * summary with the imported functions, and encodes the 168-byte header
 * whole. From stored, the stored header block, it takes only what pass 5
 * of fsck_ffs copies: the two times, the unreferenced count, the check
 * hash, the initialized count on UFS2, and each rotor that lies inside the
 * group. Every other header byte, the reserved ones included, is derived,
 * so a comparison of the two blocks holds every byte to its rule. *counts
 * receives the derived header's four counts. A
 * cluster summary longer than FS_MAXCONTIG, which nothing writes, is
 * FSIMG_ECORRUPT.
 */
fsimg_status_t
ufs_group_derive(const ufs_geometry_t *g, uint32_t c,
    const unsigned char *stored, unsigned char *block,
    const ufs_census_t *census, ufs_counts_t *counts, const char **what)
{
	const struct fs *fs = g->sb;
	const ufs_cg_layout_t *layout = &g->cg;
	uint8_t *freemap = block + layout->freeoff;
	uint8_t *inomap = block + layout->iusedoff;
	int32_t frsum[MAXFRAG] = { 0 };
	int32_t clusters[FS_MAXCONTIG + 1] = { 0 };
	uint32_t frags = ufs_group_frags(g, c), inodes = census->inodes;
	struct cg old, cg = { 0 };

	if (fs->fs_contigsumsize > FS_MAXCONTIG) {
		*what = "cluster summary size";
		return (FSIMG_ECORRUPT);
	}
	ufs_cg_decode(stored, &old);

	cg.cg_magic = CG_MAGIC;
	cg.cg_cgx = c;
	cg.cg_ndblk = frags;
	cg.cg_old_btotoff = (int32_t)layout->btotoff;
	cg.cg_old_boff = (int32_t)layout->boff;
	cg.cg_iusedoff = layout->iusedoff;
	cg.cg_freeoff = layout->freeoff;
	cg.cg_nextfreeoff = layout->nextfreeoff;
	cg.cg_clustersumoff = layout->clustersumoff;
	cg.cg_clusteroff = layout->clusteroff;
	if (fs->fs_contigsumsize > 0)
		cg.cg_nclusterblks = frags / g->frag;
	if (g->version == UFS_VERSION_1) {
		/* A short last group counts the cylinders it begins. */
		cg.cg_old_ncyl = (int16_t)(c == g->ncg - 1 ?
		    howmany(frags, g->fpg / (uint32_t)fs->fs_old_cpg) :
		    (uint32_t)fs->fs_old_cpg);
		cg.cg_old_niblk = (int16_t)g->ipg;
	} else {
		cg.cg_niblk = g->ipg;
		cg.cg_initediblk = old.cg_initediblk < g->ipg ?
		    old.cg_initediblk : g->ipg;
	}
	cg.cg_old_time = old.cg_old_time;
	cg.cg_time = old.cg_time;
	cg.cg_unrefs = old.cg_unrefs;
	cg.cg_ckhash = old.cg_ckhash;
	cg.cg_rotor = old.cg_rotor < frags ? old.cg_rotor : 0;
	cg.cg_frotor = old.cg_frotor < frags ? old.cg_frotor : 0;
	cg.cg_irotor = old.cg_irotor < g->ipg ? old.cg_irotor : 0;

	if (c == 0)
		for (uint32_t i = 0; i < UFS_ROOT_INODE; i++) {
			inomap[i / NBBY] |= (uint8_t)(1u << (i % NBBY));
			inodes++;
		}
	cg.cg_cs.cs_ndir = (int32_t)census->directories;
	cg.cg_cs.cs_nifree = (int32_t)(g->ipg - inodes);

	/*
	 * Each block of the group, the last perhaps partial: wholly free it
	 * is a free block and a free cluster; partly free its free runs are
	 * counted. A fragment past the group's end is never free.
	 */
	for (uint32_t h = 0; (uint64_t)h * g->frag < frags; h++) {
		uint32_t first = h * g->frag, free = 0;

		for (uint32_t j = first; j < first + g->frag && j < frags; j++)
			free += (freemap[j / NBBY] >> (j % NBBY)) & 1u;
		if (free == g->frag) {
			cg.cg_cs.cs_nbfree++;
			if (fs->fs_contigsumsize > 0)
				block[layout->clusteroff + h / NBBY] |=
				    (uint8_t)(1u << (h % NBBY));
		} else if (free > 0) {
			cg.cg_cs.cs_nffree += (int32_t)free;
			fsimg_ufs_fragacct(fs,
			    (uint8_t)blkmap(fs, freemap, first), frsum, 1);
		}
	}
	for (size_t i = 0; i < MAXFRAG; i++)
		cg.cg_frsum[i] = (uint32_t)frsum[i];

	/*
	 * The summary's slot 0 is never stored: it may share its bytes with
	 * the fragment map's last ones, as newfs lays the summary out.
	 */
	if (fs->fs_contigsumsize > 0) {
		fsimg_ufs_cg_clusters(fs, block + layout->clusteroff,
		    cg.cg_nclusterblks, clusters);
		for (int32_t i = 1; i <= fs->fs_contigsumsize; i++)
			fsimg_store_le32(block + layout->clustersumoff + 4 * i,
			    (uint32_t)clusters[i]);
	}
	ufs_cg_encode(&cg, block);
	*counts = (ufs_counts_t){ .ndir = cg.cg_cs.cs_ndir,
	    .nbfree = cg.cg_cs.cs_nbfree, .nifree = cg.cg_cs.cs_nifree,
	    .nffree = cg.cg_cs.cs_nffree };
	return (FSIMG_OK);
}

/* Set bits [first, end) of map. */
static void
map_set(unsigned char *map, uint64_t first, uint64_t end)
{
	for (; first < end && first % 8 != 0; first++)
		map[first / 8] |= (unsigned char)(1u << (first % 8));
	if (end - first >= 8) {
		memset(map + first / 8, 0xff, (size_t)((end - first) / 8));
		first += (end - first) / 8 * 8;
	}
	for (; first < end; first++)
		map[first / 8] |= (unsigned char)(1u << (first % 8));
}

/*
 * Seal claims and set cursor at the first: the only way to start a cursor,
 * so ufs_group_free_mark() never meets one that has not read a claim.
 */
fsimg_status_t
ufs_claims_open(ufs_claim_cursor_t *cursor, fsimg_session_t *session,
    fsimg_owner_runs_t *claims, fsimg_error_t *error)
{
	fsimg_status_t status;

	*cursor = (ufs_claim_cursor_t){ .session = session, .claims = claims };
	status = fsimg_owner_runs_seal(claims, error);
	if (status != FSIMG_OK)
		return (status);
	return (ufs_claims_next(cursor, error));
}

/* Advance the claim cursor; at the end has_run is false. One unit of work. */
fsimg_status_t
ufs_claims_next(ufs_claim_cursor_t *cursor, fsimg_error_t *error)
{
	fsimg_status_t status;

	cursor->has_run = false;
	status = fsimg_session_charge(cursor->session, 0, 0, 1, error);
	if (status == FSIMG_OK)
		status = fsimg_owner_runs_next(cursor->claims, &cursor->run,
		    error);
	if (status == FSIMG_DONE)
		return (FSIMG_OK);
	if (status == FSIMG_OK)
		cursor->has_run = true;
	return (status);
}

/*
 * Read the claims to their end, so an overlap or a malformed record past
 * the last one a group consumed is still found.
 */
fsimg_status_t
ufs_claims_drain(ufs_claim_cursor_t *cursor, fsimg_error_t *error)
{
	fsimg_status_t status = FSIMG_OK;

	while (status == FSIMG_OK && cursor->has_run)
		status = ufs_claims_next(cursor, error);
	return (status);
}

/*
 * Set in map, group c's fragment map, the bit of every fragment of the
 * group no claim covers. The cursor moves forward only and crosses
 * groups, so the groups in order read each claim once; a claim reaching
 * past the group stays current for the next.
 */
fsimg_status_t
ufs_group_free_mark(const ufs_geometry_t *g, uint32_t c,
    ufs_claim_cursor_t *cursor, unsigned char *map, fsimg_error_t *error)
{
	ufs_frag_t base = ufs_group_base(g, c);
	ufs_frag_t end = base + ufs_group_frags(g, c), pos = base, stop;
	const fsimg_owner_run_t *run = &cursor->run;
	fsimg_status_t status;

	while (pos < end) {
		if (cursor->has_run && run->end <= pos) {
			status = ufs_claims_next(cursor, error);
			if (status != FSIMG_OK)
				return (status);
		} else if (cursor->has_run && run->first <= pos) {
			pos = run->end < end ? run->end : end;
		} else {
			stop = cursor->has_run && run->first < end ?
			    run->first : end;
			map_set(map, pos - base, stop - base);
			pos = stop;
		}
	}
	return (FSIMG_OK);
}
