/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */

/*
 * Cylinder groups. The offsets of a group header's maps are not free
 * values: they follow from the superblock, and ufs_group_layout() derives
 * them once, at open, through the imported initcg() computation, which
 * also bounds them by fs_cgsize. A stored header is then held to that
 * derivation, so no map index computed from a stored offset can leave the
 * header block. Pure: no I/O and no allocation.
 */

#include "config.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freebsd/fs.h"
#include "ufs.h"

static bool	offsets_match(const ufs_cg_layout_t *, const struct cg *);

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
