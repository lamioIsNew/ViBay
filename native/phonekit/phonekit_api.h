// PhoneKit public C ABI (v1)
//
// PhoneKit is a generic in-game phone surface module for GTA VI 1.0.2.1 +
// VISE 0.8.0+: it discovers and overrides the game's phone render-target
// texture, captures keyboard navigation while an app is active, and exposes a
// small app-facing API for other modules (e.g. viBay). It contains no
// app-specific UI, catalog, store or assets.
//
// Generic host events (VISE event bus):
//   phonekit:open    { "app": "<id>", "source": "tile"|"hotkey" }   Luau -> native
//   phonekit:close   { "app": "<id>", "reason": "<why>" }          Luau -> native
//   phonekit:closed  { "app": "<id>" }                             PhoneKit -> host
//   phonekit:key     { "app": "<id>", "key": "up|down|left|right|enter|back" }
//
// Native modules resolve the API with:
//   HMODULE hm = GetModuleHandleW(L"phonekit.asi");
//   auto get_api = (PhoneKitGetApiFn)GetProcAddress(hm, "phonekit_get_api");
//   const PhoneKitApi* api = get_api ? get_api() : nullptr;
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PHONEKIT_API_VERSION 1u
#define PHONEKIT_SURFACE_BGRA8 1
#define PHONEKIT_SURFACE_RGBA8 2

typedef struct PhoneKitApi {
    uint32_t struct_size;
    uint32_t version;

    // Present a complete app surface (copied by PhoneKit). The app must be the
    // currently active app id. Format is PHONEKIT_SURFACE_BGRA8 or RGBA8.
    // Returns 1 when accepted, 0 when the app is not active / invalid args.
    int (__cdecl* present_surface)(const char* app_id, const void* pixels, int width, int height, int format);

    // Drop the current surface for app_id (keeps the app active; PhoneKit
    // restores the stock phone texture until a new surface is presented).
    int (__cdecl* clear_surface)(const char* app_id);

    // 1 when app_id is the active PhoneKit app.
    int (__cdecl* is_active)(const char* app_id);

    // Ask PhoneKit to close the active app: clears the surface, restores the
    // stock phone texture and emits phonekit:closed { "app": id }.
    int (__cdecl* request_close)(const char* app_id);

    // Current presented surface dimensions (0 when none). Returns 1 on success.
    int (__cdecl* get_surface_size)(const char* app_id, int* out_width, int* out_height);

    // Copy the active app id into out (UTF-8, NUL-terminated). Returns length
    // (0 when no app is active).
    int (__cdecl* get_active_app)(char* out, int out_size);
} PhoneKitApi;

typedef const PhoneKitApi* (__cdecl* PhoneKitGetApiFn)(void);

#ifdef __cplusplus
}
#endif
