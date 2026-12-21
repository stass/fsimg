# littlefs research and oracles

Facts and observations behind [the littlefs format
design](../specs/design-littlefs.md). The tools named here are development
oracles: none is linked into, copied into or required by fsimg.

## Sources and licenses

| Source | Identity | License |
| --- | --- | --- |
| littlefs v2.11.3 | Commit `6cb4e86540eca0d9ba62500a298385c9d863c8be`; release archive SHA-256 `15521be8aaed133c453e7337714e029a9f62480ab41f59c4ba5d18297a076207` | BSD-3-Clause |
| littlefs v2.0.0, v2.1.4, v2.2.0, v2.2.1, v2.3.0, v2.4.0, v2.5.1 | Release archives of the upstream repository | BSD-3-Clause |
| `mklittlefs` | `earlephilhower/mklittlefs`, Homebrew formula 4.1.0; not yet run | MIT |
| `littlefs-python` | `jrast/littlefs-python`; not yet run | BSD-3-Clause |

v2.11.3 writes disk version 2.1; v2.5.1 and v2.0.0 write 2.0.

## Method

The observations below come from three scratch programs, not yet part of the
repository: a harness that runs the reference over a memory block device,
reports any program of bytes that are not erased and can save the volume
after every program and erase; a structure dumper written from the design
rather than from the reference's code; and a prototype of the writer's
layout. The harness was built with AddressSanitizer. `tools/littlefs/`
replaces them, and the experiments of the design are complete only when run
from there.

## Observations

* **Superblock configuration.** After the reference rewrote the first pair,
  another entry's name tag lay between the superblock's name and its
  configuration, so the configuration was not at offset 20.
* **Ids out of order.** A rewritten log can name a higher id before a lower
  one. It was common: 125 of 137 states in one run.
* **Expanded superblock.** With frequent relocation the first pair held only
  the superblock entry, with a hard tail to the pair holding the
  configuration again and the root's files.
* **Writer layout.** Volumes in the design's layout, disk version 2.0, were
  mounted, listed with matching content, left unchanged by a read-only
  mount, then modified (append, create, remove, rename, new directory),
  remounted and listed by v2.11.3 and v2.5.1. Block sizes 256, 512, 1024,
  4096, 65536 and 131072; program and cache sizes 16 and 64, and 256 and 256
  except at block size 256; inline limits 0 and one eighth of a block. All
  44 runs passed, with no program of unerased bytes.
* **Skip lists.** The closed form agreed with a direct sum of block
  capacities for the first 3000 blocks at block sizes 128, 256, 512 and
  4096. Sequential reads of a 65541-block file followed 9.00 pointers per
  block from the head and 1.00 with a kept path. The longest search among
  files of up to 1024 blocks followed 18 pointers.
* **Power loss.** The volume was examined after each of 623 programs and
  erases in five sequences of creations, renames, removals, directory splits
  and relocations, under v2.11.3. The rules of the design gave the
  reference's own listing in 617. In the other 6, and in 7 of 10 states of a
  directed run, a move was unfinished and the reference's listing also left
  out the entry after the move's source. In all 7 of the directed run the
  entry returned after the reference's next write, and the listing then
  matched. Whenever the list and the tree differed, bit 31 of the state was
  set. When block 0 lacked the signature, it was blank.
* **Disk version.** v2.5.1 and v2.0.0 refused a 2.1 volume with "Corrupted
  dir pair", not with a version error.
* **Inline files and small caches.** v2.11.3 read and modified inline files
  of up to 1000 bytes correctly with caches of 16, 64 and 256 bytes, and
  read them with a cache of 8. In the design review's runs v2.0.0 failed 100
  of 240, each with a cache smaller than the inline limit, and v2.5.1 and
  v2.11.3 failed none.
* **Entry limit.** In the design review's runs a prototype writer that put
  254 entries in a pair made v2.0.0, v2.1.4, v2.2.0, v2.2.1, v2.3.0 and
  v2.4.0 each fail 50 of 240 configurations: a file created in that pair was
  lost although create, write and close succeeded. The failures broken down,
  v2.0.0 and v2.1.4, were all at 65536-byte blocks. With 253 entries v2.0.0
  and v2.4.0 passed all 240, and v2.5.1 and v2.11.3 had passed with 254. With
  253 the prototype above passed 32 of 32 runs under v2.5.1 and v2.11.3.
* **Torn commits.** In the design review's runs a v2.5.1 file creation cut
  after one, two or three programs left whole tags followed by erased bytes.
  Flipping bit 31 of the last commit's first tag on a v2.5.1 volume hid that
  commit. Under the design's rules every state of two of the power-loss
  sequences above, and of the writer runs, ended with no pair reported torn
  once the operations had completed.

## Open

* E1: `mklittlefs` and `littlefs-python` volumes, a version 1 volume, a
  grown volume with an expanded superblock. The version 1 positions are read
  from the source only.
* E4: programs cut short in the middle, and images of real devices.
* E5: the first release after v2.0.0 that handles inline files larger than
  its cache.
* E6: block sizes above 131072, and further program and cache sizes.
* E7: all of it.
