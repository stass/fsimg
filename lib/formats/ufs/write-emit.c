/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
 */
#include "config.h"

#include "write-ufs.h"

/*
 * Emission (specs/design-ufs-driver.md, Emission): entries, groups and
 * superblocks. Until it is written the writer plans and refuses to emit;
 * the writer descriptor is unregistered, so only code that names it can
 * reach this.
 */
fsimg_status_t
ufs_write_emit(fsimg_writer_t *writer, fsimg_emit_t *emit,
    fsimg_error_t *error)
{
	(void)writer;
	(void)emit;
	return (fsimg_error_set(error, FSIMG_EUNSUPPORTED, 0, FSIMG_OP_WRITER,
	    "UFS emission is not implemented"));
}
