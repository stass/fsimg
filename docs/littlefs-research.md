# littlefs research and oracles

Facts and observations behind [the littlefs format
design](../specs/design-littlefs.md). The tools named here are development
oracles: none is linked into, copied into or required by fsimg.

## Sources and licenses

| Source | Identity | License |
| --- | --- | --- |
| littlefs v2.11.3 | Commit `6cb4e86540eca0d9ba62500a298385c9d863c8be`; release archive SHA-256 `15521be8aaed133c453e7337714e029a9f62480ab41f59c4ba5d18297a076207` | BSD-3-Clause |
| littlefs v2.0.0, v2.1.4, v2.2.0, v2.2.1, v2.3.0, v2.4.0, v2.5.1 | Release archives of the upstream repository | BSD-3-Clause |
| `mklittlefs` | `earlephilhower/mklittlefs`, Homebrew formula 4.1.0, built on littlefs v2.11.1 | MIT |
| `littlefs-python` | `jrast/littlefs-python` 0.19.2, built on littlefs v2.11 | BSD-3-Clause |

v2.11.3 writes disk version 2.1; v2.5.1 and v2.0.0 write 2.0.

## Method

Three programs under `tools/littlefs/` produce the evidence: `lfsref.c` runs a
reference release over an image, refuses to program bytes that are not erased
and can save the volume after every program, erase and partial program;
`lfsdump.rb` lists and checks a volume from the design's text, sharing no code
with the driver; `capture.rb` and `qualify.rb` record power-loss states and
drive the writer matrix. `test/littlefs-integration.rb` compares fsimg with
the recorded states. Observations up to v2.5.1's and v2.11.3's first writer
runs came from scratch forerunners of these programs.

## Observations

* **Superblock configuration.** After the reference rewrote the first pair,
  another entry's name tag lay between the superblock's name and its
  configuration, so the configuration was not at offset 20.
* **Ids out of order.** A rewritten log can name a higher id before a lower
  one. It was common: 125 of 137 states in one run.
* **Expanded superblock.** With frequent relocation the first pair held only
  the superblock entry, with a hard tail to the pair holding the
  configuration again and the root's files.
* **Moved superblock.** v2.0.0, v2.4.0 and v2.5.1 left the pair at blocks 0
  and 1 with a hard tail and no superblock entry once it had been rewritten
  `block_cycles` times: at the default of 500, after about 1000 writes with
  512-byte blocks and programs. All of them and v2.11.3 mounted and listed
  the nine volumes, and fsimg listed the same entries. v2.11.3 keeps the
  entry.
* **Padding overflow.** A v2.0.0 volume with 2048-byte programs held commits
  whose padding length had lost its high bits, followed by erased bytes that
  read as one valid tag.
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
  The driver, run on the 396 states of four further sequences, listed what
  the reference does in 393; the other 3 were unfinished moves of the kind
  above.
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
* **Name order.** v2.0.0 and v2.11.3 sort a name after every longer name it
  is a prefix of. A `littlefs-python` volume held `ZZZZZZ14` before
  `ZZZZZZ1`. A directory of the 59 names `a`, `aa`, `aaa` and so on, over
  several pairs in the usual string order, left 50 that neither release
  could open; in the format's order both opened all 59.
* **Other producers.** `mklittlefs` volumes at 11 block sizes from 128 to
  4194304 and page sizes 16 and 256, 21 in all, and `littlefs-python` volumes
  at block sizes 128, 256, 512, 4096, 65536, 262144, 1048576 and 4194304,
  program sizes 16 and 256 and both disk versions, 30 in all, read under the
  design's rules with every file's content equal and every verification rule
  holding. `mklittlefs` leaves out a directory with no file below it.
* **Large volumes.** `littlefs-python` volumes of `2^31` blocks of 512, 4096,
  131072 and 4194304 bytes, the largest 8 PiB, and of `2^28` blocks of 4096
  bytes, kept in a sparse store in memory, read the same way. Their pairs and
  files lay at block addresses up to 1334220847. A file of `2^31 - 1` bytes at
  a block size of 1 MiB read back with equal content.
* **Grown volumes.** At block sizes 512 and 4096 and both disk versions, a
  volume of 64 blocks whose first pair had been relocated was grown to 4096
  blocks and written to. Its superblock chain and content read correctly.
* **Torn commits.** In the design review's runs a v2.5.1 file creation cut
  after one, two or three programs left whole tags followed by erased bytes.
  Flipping bit 31 of the last commit's first tag on a v2.5.1 volume hid that
  commit. Under the design's rules every state of two of the power-loss
  sequences above, and of the writer runs, ended with no pair reported torn
  once the operations had completed.

* **Interrupted states.** Every program and erase of five scenarios (creation,
  removal, renaming, splitting and relocation) on v2.0.0, v2.4.0, v2.5.1 and
  v2.11.3, with programs also cut every 7 bytes, gave 9198 distinct volumes.
  fsimg's extraction of each had the names, sizes and content the reference
  listed after its next write.
* **Writer matrix.** fsimg's volumes at each of the 14 block sizes from 512 to
  4194304 passed `qualify.rb` on v2.0.0, v2.4.0, v2.5.1 and v2.11.3 with
  program and cache sizes 16 and 64, 256 and 256, and 512 and 512, with a pair
  filled to 253 entries, and inline limits 0 and above: 336 of 336.
  At disk version 2.1 the same volumes passed on v2.11.3, 84 of 84. In a
  separate run v2.0.0, v2.4.0 and v2.5.1 refused to mount one with error -22,
  an invalid version: it has no forward CRC for them to take as damage.
* **Inline files and caches.** With a 64-byte cache and inline files of up to
  512 bytes, v2.0.0 to v2.0.4 crashed listing the volume. v2.0.5, v2.1.4,
  v2.2.1, v2.3.0, v2.4.0, v2.4.2, v2.5.0, v2.5.1 and v2.11.3 listed it with
  matching content and appended to an inline file.
* **Version 1.** A volume formatted by v1.7.2 has the superblock positions the
  design gives, and fsimg refuses it as version 1.
* **Producers.** fsimg verified and extracted, with matching content, 21
  volumes of `mklittlefs` at 11 block sizes from 128 to 4194304 and 24 of
  `littlefs-python` 0.19.2 at both disk versions, and verified two sparse ones
  of `2^31` blocks of 512 bytes and `2^28` of 4096. A forerunner of
  `lfsdump.rb` read volumes of up to 8 PiB. `mklittlefs` leaves out
  directories with no file below them.
* **Scale.** fsimg wrote and verified a directory of 100000 entries, 5000
  directories, which v2.0.0 listed, and a file of `2^31 - 1` bytes at a block
  size of 512.

## Open

* E4: images of real devices, and of media that are never erased.
