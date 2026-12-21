# Voice-over in more languages

A game with voice-over in more languages needs one line of dialog in each
language, and a way to change the language while the game runs. Rakit Audio
has no language setting: the file interface of the game chooses the file.
So the event files stay the same for all languages, and a new language needs
no change of the code or of the event files.

The example on this page is
[tests/docs/voice_languages.c](../tests/docs/voice_languages.c), which the
tests build and run with the files of [tests/docs/data](../tests/docs/data).

## Files

The event file names the line with no language:

<!-- example: tests/docs/data/dialog.toml#dialog -->
```toml
[events.hello]
sounds = ["voice/hello.wav"]
load = "decoded"

[events.bye]
sounds = ["voice/bye.wav"]
load = "decoded"
```

The sound files are in one folder for each language:

```text
dialog.toml
voice/en/hello.wav
voice/en/bye.wav
voice/de/hello.wav
voice/de/bye.wav
voice/fr/bye.wav
```

The French folder has no `hello.wav`, so that the example shows a missing
file.

## The file interface

A file interface around the one of the game (here the desktop files) adds
the folder of the language to each path in a folder `voice`. It keeps the
paths of the voice files that the context loaded. This one keeps at most 64
paths: the load of one more voice file fails, so that no file silently
stays in the old language. A game with more voice files keeps a larger
list.

<!-- example: tests/docs/voice_languages.c#interface -->
```c
#define MAX_VOICE_FILES 64
#define MAX_PATH_LENGTH 256

/* A file interface around another one. A path with a folder "voice" opens
 * the file in the folder of the language: "voice/hello.wav" opens
 * "voice/de/hello.wav". It keeps the paths of the voice files that the
 * context loaded, so that it can tell the context about a change. */
typedef struct language_files {
    rkau_file_interface inner;
    const char* language;
    char voice_paths[MAX_VOICE_FILES][MAX_PATH_LENGTH];
    size_t voice_path_lengths[MAX_VOICE_FILES];
    size_t voice_count;
} language_files;

/* Gives the place after "voice/" in the path, or 0 when the path has no
 * folder "voice". */
static size_t voice_folder_end(const char* path, size_t length) {
    for (size_t i = 0; i + 6 <= length; ++i) {
        if ((i == 0 || path[i - 1] == '/') && memcmp(path + i, "voice/", 6) == 0) {
            return i + 6;
        }
    }
    return 0;
}

/* Keeps the path of a voice file. Gives 0 when there is no room: then the
 * file could not change its language, so its load fails. */
static int remember_voice_path(language_files* files, const char* path, size_t length) {
    for (size_t i = 0; i < files->voice_count; ++i) {
        if (files->voice_path_lengths[i] == length &&
            memcmp(files->voice_paths[i], path, length) == 0) {
            return 1;
        }
    }
    if (files->voice_count == MAX_VOICE_FILES || length > MAX_PATH_LENGTH) {
        return 0;
    }
    memcpy(files->voice_paths[files->voice_count], path, length);
    files->voice_path_lengths[files->voice_count] = length;
    ++files->voice_count;
    return 1;
}

static rkau_result language_load(void* user_data, const char* path, size_t path_length,
                                 const void** out_data, size_t* out_size) {
    language_files* files = user_data;
    const size_t folder_end = voice_folder_end(path, path_length);
    if (folder_end == 0) {
        return files->inner.load(files->inner.user_data, path, path_length, out_data, out_size);
    }
    char language_path[MAX_PATH_LENGTH];
    const int length =
        snprintf(language_path, sizeof(language_path), "%.*s%s/%.*s", (int)folder_end, path,
                 files->language, (int)(path_length - folder_end), path + folder_end);
    if (length < 0 || (size_t)length >= sizeof(language_path) ||
        !remember_voice_path(files, path, path_length)) {
        fprintf(stderr, "no room for the voice file %.*s\n", (int)path_length, path);
        return RKAU_ERROR_FILE_READ;
    }
    const rkau_result result = files->inner.load(files->inner.user_data, language_path,
                                                 (size_t)length, out_data, out_size);
    printf("%s %s\n", result == RKAU_OK ? "load" : "no file", language_path);
    return result;
}

static void language_release(void* user_data, const void* data, size_t size) {
    language_files* files = user_data;
    files->inner.release(files->inner.user_data, data, size);
}
```

The context gets this file interface in place of the desktop files:

<!-- example: tests/docs/voice_languages.c#setup -->
```c
    static language_files files;
    rkau_desktop_files_get_interface(desktop, &files.inner);
    files.language = "en";

    rkau_context_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.version = RKAU_VERSION;
    desc.sample_rate = 48000;
    desc.channel_count = 2;
    desc.allocator.allocate = heap_allocate;
    desc.allocator.deallocate = heap_deallocate;
    desc.files.user_data = &files;
    desc.files.load = language_load;
    desc.files.release = language_release;
```

## Change the language

`rkau_file_changed` tells the context that a file changed. For a sound file,
the instances that play keep the old line until they end, and the next play
of each event uses the new file
([adr/0017-hot-reload.md](adr/0017-hot-reload.md)). So a change of the
language is a "change" of each voice file:

<!-- example: tests/docs/voice_languages.c#change -->
```c
/* Changes the language. The instances that play keep their line, and the
 * next play of each voice event uses the new language. */
static rkau_result set_language(rkau_context* context, language_files* files,
                                const char* language) {
    files->language = language;
    rkau_result first_error = RKAU_OK;
    for (size_t i = 0; i < files->voice_count; ++i) {
        /* A file that is missing in the new language keeps the old one: go
         * on with the other files. */
        const rkau_result result =
            rkau_file_changed(context, files->voice_paths[i], files->voice_path_lengths[i]);
        if (result != RKAU_OK && first_error == RKAU_OK) {
            first_error = result;
        }
    }
    return first_error;
}
```

The program plays the line "hello" in English, changes the language to
German and plays it again, and then changes the language to French. Its
output shows the files that the file interface opened, or could not open:

```text
load voice/en/hello.wav
load voice/en/bye.wav
load voice/de/hello.wav
load voice/de/bye.wav
no file voice/fr/hello.wav
load voice/fr/bye.wav
hello keeps the old language
```

The file of "hello" is missing in French. So `rkau_file_changed` gives an
error for it, the diagnostics callback gets a warning, and "hello" keeps the
German file. The loop goes on, so "bye" changes to French.

## Notes

- The ids of the events, and the handles of the instances, stay valid after
  a change of the language.
- A voice file that is missing at the first load is a warning too, and the
  event plays no sound. A game can open the file of a default language in
  place of a missing one.
- With the load mode `stream`, the stream interface of the game opens the
  files, so it adds the folder of the language too. Each play opens its file
  again, so a stream needs no call of `rkau_file_changed`. Only a stream with
  a part after its loop needs it, because the start of that part stays in
  memory.
- The markers of a WAV file come from the file of the language, so
  subtitles from markers follow the language too
  ([event files](event-files.md#markers)).
- The same way works for other sounds that change with a setting, for
  example a voice of the player character that the player chooses.
