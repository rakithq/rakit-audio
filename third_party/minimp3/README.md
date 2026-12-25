# minimp3

The MP3 decoder of Rakit Audio. See
[ADR 0028](../../docs/adr/0028-minimp3-for-mp3.md) for the choice.

| | |
| --- | --- |
| Project | https://github.com/lieff/minimp3 |
| File | `minimp3.h` (2026-12-13) |
| Commit | `a86cb039a949337a271c7a342a73b3392628a882` (master, 2026-12-13) |
| Git blob of `minimp3.h` | `f2faac750d2d10fd91cd3b1604695dbb91d0a610` |
| SHA-256 of `minimp3.h` | `4cad6217a2aacbe0a0b3daef92832dc8b3c9157fead653b22d8e725708fb49a1` |
| Git blob of `LICENSE` | `2c4afabdb632b5d68e60c9fe9fe0b0819676a729` |
| Licence | CC0 1.0 (public domain), so a game needs no notice. |

The files are the upstream files with no change. `git hash-object FILE`
gives the blob ids above, and the GitHub API gives the same ids:

```sh
gh api "repos/lieff/minimp3/contents/minimp3.h?ref=a86cb039a949337a271c7a342a73b3392628a882" --jq .sha
```

The commit contains the fix of 2026-12-11 for reads after the end of the data
(`601b520ca4cb72937a11bfb8e257d27d0205d895`). Do not use an older one.

Upstream also has `minimp3_ex.h`, which reads tags and whole files. Rakit
Audio does not use it: `src/codec/mp3_file.cpp` does this work.

`src/codec/mp3_dec.c` compiles the decoder with the settings of Rakit Audio.
To update the decoder:

1. Download `minimp3.h` and `LICENSE` of a newer commit from
   `https://raw.githubusercontent.com/lieff/minimp3/<commit>/<file>`.
2. Check the blob ids with the command above, and update this table.
3. Read the changes for calls of the C heap or new static state, and for a new
   function that is not `static`: `src/codec/mp3_dec.c` gives each of them a
   name with the prefix of the library. Read also the changes of
   `mp3dec_t`, `L3_read_side_info()` and the two functions of the bit
   reservoir: `src/codec/mp3_dec.c` uses them.
4. Run all tests, the heap check and the fuzz test.
