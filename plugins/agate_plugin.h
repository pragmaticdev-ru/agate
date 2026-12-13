/*
 * agate converter-plugin ABI, version 1 (Windows x64 only).
 *
 * A plugin is a DLL placed in the `plugins/` directory next to `agate.exe`.
 * It exports exactly one symbol:
 *
 *     __declspec(dllexport) const AgatePluginV1* agate_plugin_v1(void);
 *
 * agate never loads the DLL into its own process: it spawns
 * `agate.exe --plugin-host` which loads the DLL, calls into it and exits. A
 * crash, C++ exception or hang inside the plugin therefore cannot take the
 * application down.
 */

#ifndef AGATE_PLUGIN_H
#define AGATE_PLUGIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AGATE_PLUGIN_ABI_VERSION 1

/* One input extension and the system output format it converts to. */
typedef struct AgatePluginFormat {
    /* Input extension: lowercase letters/digits, no dot, [a-z0-9]{1,16}. */
    const char* extension;
    /* Output format: one of pdf,png,jpg,jpeg,webp,bmp,tif,tiff. */
    const char* output;
} AgatePluginFormat;

typedef struct AgatePluginV1 {
    /* Must be AGATE_PLUGIN_ABI_VERSION. */
    uint32_t abi_version;
    /* Unique id, [a-z0-9._-]{1,64}. */
    const char* id;
    /* Display name (UTF-8). */
    const char* name;
    /* Version string (UTF-8). */
    const char* version;
    /* Number of entries in `formats` (1..64). */
    uint32_t format_count;
    const AgatePluginFormat* formats;

    /*
     * Convert `src` (a UTF-8 file path) into `dst` (a path in a writable temp
     * directory). Return 0 on success; any other value is an error and the
     * message must be written into `err` as a NUL-terminated UTF-8 string.
     *
     * Do NOT let a C++ exception or a panic cross this boundary (undefined
     * behaviour). The function may be called from a worker thread that is not
     * the one that loaded the DLL.
     */
    int32_t (*convert)(const char* src, const char* dst, char* err, size_t err_cap);

    /* Optional (may be NULL). */ 
    void (*shutdown)(void);
} AgatePluginV1;

__declspec(dllexport) const AgatePluginV1* agate_plugin_v1(void);

/* ===== Search plugins, ABI v1 ===== */
#define AGATE_SEARCH_ABI_VERSION 1
/* Maximum media types one search plugin declares. */
#define AGATE_SEARCH_ACCEPT_MAX 16
/* Budget (ms) of the plugin's `shutdown`; the host exits anyway afterwards. */
#define AGATE_SEARCH_SHUTDOWN_MS 5000

/*
 * Callbacks the host hands to the plugin at `start`. `emit` delivers ONE
 * complete JSON message (UTF-8) to the application; it may be called from any
 * plugin thread, the message is borrowed for the duration of the call (the
 * host copies it). Returns 0 when queued, non-zero when dropped (overloaded).
 */
typedef struct AgateSearchHostV1 {
    void* user;
    int32_t (*emit)(void* user, const uint8_t* message, size_t len);
} AgateSearchHostV1;

/*
 * A search plugin is a LONG-LIVED service: agate starts one host process
 * (`agate --plugin-host serve <library>`) per search plugin for the whole
 * session. The host calls `start` once, then forwards JSON messages:
 *
 *     application --(stdin)--> host --handle()--> plugin
 *     application <--(stdout)- host <-emit()---- plugin
 *
 * Message bodies are documented in SEARCH_API.ru.md / SEARCH_API.en.md.
 */
typedef struct AgateSearchPluginV1 {
    /* Must be AGATE_SEARCH_ABI_VERSION. */
    uint32_t abi_version;
    /* Unique id, [a-z0-9._-]{1,64}. */
    const char* id;
    /* Display name (UTF-8). */
    const char* name;
    /* Version string (UTF-8). */
    const char* version;
    /* Media types the plugin indexes, "type/subtype" lowercase (1..16). */
    uint32_t accept_count;
    const char* const* accept;

    /*
     * Start the service: create the runtime, read the plugin's own TOML config
     * at `config_path`, open/create the index in `data_dir` (the plugin owns
     * that directory). Returns 0 on success; otherwise non-zero and a
     * NUL-terminated UTF-8 reason in `err`. The plugin reports "ready" or
     * "unconfigured" through host->emit. Do NOT create threads or a runtime
     * from DllMain: `start` is the first call the plugin receives.
     */
    int32_t (*start)(const AgateSearchHostV1* host, const char* config_path,
                     const char* data_dir, char* err, size_t err_cap);

    /*
     * Handle ONE application message (a complete UTF-8 JSON object, `len`
     * bytes, borrowed for the call). Must return immediately: 0 = accepted
     * (replies and events arrive later through host->emit), non-zero =
     * rejected (reason in `err`). Never let a C++ exception or a panic cross
     * this boundary.
     */
    int32_t (*handle)(const uint8_t* message, size_t len, char* err, size_t err_cap);

    /* Cancel everything, flush and close persistent state. Must return within
     * AGATE_SEARCH_SHUTDOWN_MS; after it returns no `emit` call is in flight.
     * The host process exits afterwards without unloading the library. */
    void (*shutdown)(void);
} AgateSearchPluginV1;

/* A library may export agate_plugin_v1, agate_plugin_search_v1 or both (then
 * both descriptors must declare the same `id`). */
__declspec(dllexport) const AgateSearchPluginV1* agate_plugin_search_v1(void);

#ifdef __cplusplus
}
#endif

#endif /* AGATE_PLUGIN_H */
