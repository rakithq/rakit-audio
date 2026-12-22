# stb_vorbis

The Ogg Vorbis decoder of Rakit Audio. See
[ADR 0008](../../docs/adr/0008-stb-vorbis-for-ogg-vorbis.md) for the choice.

| | |
| --- | --- |
| Project | https://github.com/nothings/stb |
| File | `stb_vorbis.c`, version 1.25 (2026-11-19) |
| Commit | `6b5799bae8a1fe3792691ef4b72ae26434c3e799` (master, 2026-11-19) |
| Git blob of `stb_vorbis.c` | `ca371fce974f5ace7a050a73a1047f1059546343` |
| Git blob of `LICENSE` | `48b774af49c4a552d5593e005da685af27be2f20` |
| Licence | Public domain (ALTERNATIVE B in `LICENSE`). Rakit Audio uses this option, so a game needs no notice. |

The files are the upstream files with no change. `git hash-object FILE`
gives the blob ids above, and the GitHub API gives the same ids:

```sh
gh api "repos/nothings/stb/contents/stb_vorbis.c?ref=6b5799bae8a1fe3792691ef4b72ae26434c3e799" --jq .sha
```

`src/codec/vorbis_stb.c` compiles the decoder with the settings of Rakit
Audio and without the C heap. To update the decoder:

1. Download `stb_vorbis.c` and `LICENSE` of a newer commit from
   `https://raw.githubusercontent.com/nothings/stb/<commit>/<file>`.
2. Check the blob ids with the command above, and update this table.
3. Read the changes for new calls of `malloc`, `free`, `alloca`, `qsort`
   or new static state, and update `src/codec/vorbis_stb.c` if needed. Read
   also the changes of `inverse_mdct()` and of the tables `A`, `B`, `C` and
   `bit_reverse`: `src/codec/vorbis_stb.c` replaces them.
4. Run all tests, the heap check and the fuzz test.
