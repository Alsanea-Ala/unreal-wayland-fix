#define _GNU_SOURCE
#include <dlfcn.h>
#include <link.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#define AUTOSIZED_DIALOG "ue.wayland.autosized_dialog" // The property is destroyed with the SDL window.
#define WAYLAND_TOPLEVEL "ue.wayland.toplevel"
#define TOOLKIT_TOPLEVEL "ue.wayland.toolkit_toplevel"
#define TOOLKIT_MIN_SIZE "ue.wayland.toolkit_min_size"
#define REQUESTED_X "ue.wayland.requested_x"
#define REQUESTED_Y "ue.wayland.requested_y"

static bool is_popup(SDL_Window *window)
{
    return window &&
        (SDL_GetWindowFlags(window) & (SDL_WINDOW_TOOLTIP | SDL_WINDOW_POPUP_MENU));
}

static void enable_tooltip_input(SDL_Window *window)
{
    if (!(SDL_GetWindowFlags(window) & SDL_WINDOW_TOOLTIP) ||
        !SDL_GetWindowParent(window))
        return;

    void *surface = SDL_GetPointerProperty(
        SDL_GetWindowProperties(window),
        SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER,
        NULL);

    static void (*set_input_region)(void *, void *);

    if (!set_input_region) {
        void *wayland = dlopen("libwayland-client.so.0", RTLD_NOW | RTLD_LOCAL);
        if (!wayland)
            return;

        set_input_region = dlsym(wayland, "wl_surface_set_input_region");
        if (!set_input_region)
            return;
    }

    // SDL clears the input region of every tooltip. Unreal puts interactive panels such
    // as the color picker in a tooltip window, so restore the whole surface as clickable.
    if (surface)
        set_input_region(surface, NULL);

    fprintf(stderr,
            "UE Wayland dialog workaround: enabled input on tooltip window %u\n",
            SDL_GetWindowID(window));
}

static bool uses_local_mouse(SDL_Window *window)
{
    return window && (SDL_GetWindowFlags(window) & SDL_WINDOW_UTILITY) &&
        !SDL_GetWindowParent(window) &&
        SDL_GetBooleanProperty(SDL_GetWindowProperties(window), AUTOSIZED_DIALOG, false);
}

#if defined(__x86_64__)
typedef struct {
    const char *name;
    const unsigned char *build_id;
    size_t build_id_size;
    size_t native_window_offset;
    size_t grid_origin_offset;
    size_t grid_offset_offset;
    size_t grid_dimensions_offset;
} SlateProfile;

static const unsigned char ue_583_build_id[] = {
    0xa2,0xbd,0xd7,0x3e,0x12,0xab,0xeb,0x6e,0x46,0xdd,
    0x46,0xb1,0x23,0x16,0x44,0x40,0xf6,0x13,0xa4,0xdc
};

static const unsigned char ue_590_build_id[] = {
    0x8d,0x8d,0xdf,0x3f,0x48,0x00,0x60,0x58,0x3e,0xee,
    0xc1,0x28,0x97,0xe0,0x0e,0x9c,0x1a,0xd5,0x97,0x67
};

static const SlateProfile slate_profiles[] = {
    {
        .name = "UE 5.8.3",
        .build_id = ue_583_build_id,
        .build_id_size = sizeof(ue_583_build_id),
        .native_window_offset = 0x598,
        .grid_origin_offset = 0xc8,
        .grid_offset_offset = 0xd0,
        .grid_dimensions_offset = 0xd8,
    },
    {
        .name = "UE 5.9.0",
        .build_id = ue_590_build_id,
        .build_id_size = sizeof(ue_590_build_id),
        .native_window_offset = 0x5a0,
        .grid_origin_offset = 0xc8,
        .grid_offset_offset = 0xd0,
        .grid_dimensions_offset = 0xd8,
    },
};

typedef struct {
    void *base;
    const SlateProfile *profile;
    const SlateProfile *matched;
} SlateBuildQuery;

static int match_slate_build(struct dl_phdr_info *object, size_t size, void *base)
{
    (void)size;
    SlateBuildQuery *query = base;
    if ((void *)object->dlpi_addr != query->base)
        return 0;

    for (int i = 0; i < object->dlpi_phnum; ++i) {
        const ElfW(Phdr) *segment = &object->dlpi_phdr[i];
        if (segment->p_type != PT_NOTE)
            continue;
        const unsigned char *p = (const unsigned char *)(object->dlpi_addr + segment->p_vaddr);
        const unsigned char *end = p + segment->p_filesz;
        while ((size_t)(end - p) >= sizeof(ElfW(Nhdr))) {
            ElfW(Nhdr) note;
            memcpy(&note, p, sizeof(note));
            p += sizeof(note);
            size_t names = ((size_t)note.n_namesz + 3) & ~(size_t)3;
            size_t data = ((size_t)note.n_descsz + 3) & ~(size_t)3;
            if (names + data > (size_t)(end - p))
                break;
            if (note.n_type == NT_GNU_BUILD_ID && note.n_namesz == 4 &&
                note.n_descsz == query->profile->build_id_size && !memcmp(p, "GNU", 4) &&
                !memcmp(p + names, query->profile->build_id, query->profile->build_id_size)) {
                query->matched = query->profile;
                return 1;
            }
            p += names + data;
        }
    }
    return 0;
}

static const SlateProfile *find_slate_profile(void *base)
{
    for (size_t i = 0; i < sizeof(slate_profiles) / sizeof(slate_profiles[0]); ++i) {
        SlateBuildQuery query = {
            .base = base,
            .profile = &slate_profiles[i],
            .matched = NULL,
        };
        dl_iterate_phdr(match_slate_build, &query);
        if (query.matched)
            return query.matched;
    }
    return NULL;
}

typedef struct { float x, y; } SlatePoint;
static bool popup_origin(SDL_Window *popup, SlatePoint *origin)
{
    *origin = (SlatePoint){0, 0};
    for (SDL_Window *p = popup; p; p = SDL_GetWindowParent(p)) {
        int x, y;
        if (!SDL_GetWindowPosition(p, &x, &y))
            return false;
        origin->x += x;
        origin->y += y;
        if (!is_popup(p))
            return SDL_GetBooleanProperty(SDL_GetWindowProperties(p), WAYLAND_TOPLEVEL, false);
    }
    return false;
}

#define SLATE_WITHIN "_ZNK7SWindow24IsScreenspaceMouseWithinEN2UE5Slate27FDeprecateVector2DParameterE"
bool slate_mouse_within(void *window, SlatePoint cursor) __asm__(SLATE_WITHIN);
bool slate_mouse_within(void *window, SlatePoint cursor)
{
    static bool (*within)(void *, SlatePoint);
    static void *(*get_grid)(void *);
    static SlatePoint (*get_origin)(void *);
    static void (*set_origin)(void *, SlatePoint);
    static SDL_Window *(*get_handle)(const void *);
    static const void *linux_window_vptr;
    static bool (*set_area)(void *, const SlatePoint *, const SlatePoint *, const SlatePoint *);
    static const SlateProfile *profile;

    if (getenv("UE_WAYLAND_SLATE") &&
        strcmp(getenv("UE_WAYLAND_SLATE"), "off") == 0) {
        if (!within)
            within = dlsym(RTLD_NEXT, SLATE_WITHIN);
        return within && within(window, cursor);
    }

    if (!within) {
        within = dlsym(RTLD_NEXT, SLATE_WITHIN);
        Dl_info info;
        void *core = dlopen("libUnrealEditor-SlateCore.so", RTLD_NOW | RTLD_NOLOAD);
        if (core && dladdr(dlsym(core, "_ZN7SWindow14GetHittestGridEv"), &info))
            profile = find_slate_profile(info.dli_fbase);

        if (profile) {
            get_grid = dlsym(core, "_ZN7SWindow14GetHittestGridEv");
            get_origin = dlsym(core, "_ZNK7SWindow19GetPositionInScreenEv");
            set_origin = dlsym(core, "_ZN7SWindow23SetCachedScreenPositionEN2UE5Slate27FDeprecateVector2DParameterE");
            get_handle = dlsym(RTLD_DEFAULT, "_ZNK12FLinuxWindow7GetHWndEv");
            const char *table = dlsym(RTLD_DEFAULT, "_ZTV12FLinuxWindow");
            if (table)
                linux_window_vptr = table + 2 * sizeof(void *);
            set_area = dlsym(core, "_ZN12FHittestGrid14SetHittestAreaERKN2UE5Slate27FDeprecateVector2DParameterES4_S4_");
            if (getenv("UE_WAYLAND_DEBUG") && strcmp(getenv("UE_WAYLAND_DEBUG"), "0") != 0)
                fprintf(stderr, "UE Wayland: enabled Slate profile %s\n", profile->name);
        } else if (getenv("UE_WAYLAND_DEBUG") && strcmp(getenv("UE_WAYLAND_DEBUG"), "0") != 0) {
            fprintf(stderr, "UE Wayland: no verified Slate profile; using SDL fixes only\n");
        }
        if (core)
            dlclose(core);
    }
    SDL_Window *focus = SDL_GetMouseFocus();
    bool focused_popup = false;
    if (is_popup(focus) && profile && get_handle && linux_window_vptr && set_origin && get_origin) {
        // SWindow::NativeWindow in the build checked above; hit testing can visit several windows.
        void *native, *vptr = NULL;
        memcpy(&native, (char *)window + profile->native_window_offset, sizeof(native));
        if (native)
            memcpy(&vptr, native, sizeof(vptr));
        SlatePoint actual;
        if (vptr == linux_window_vptr && get_handle(native) == focus && popup_origin(focus, &actual)) {
            focused_popup = true;
            SlatePoint cached = get_origin(window);
            if (fabsf(actual.x - cached.x) > 1 || fabsf(actual.y - cached.y) > 1)
                set_origin(window, actual);
        }
    }
    bool inside = within && within(window, cursor);
    if (!inside || !get_grid || !get_origin || !set_area)
        return inside;
    int x, y;
    SlatePoint origin = get_origin(window);
    if (!focused_popup && (!focus || !SDL_GetBooleanProperty(SDL_GetWindowProperties(focus), WAYLAND_TOPLEVEL, false) ||
        uses_local_mouse(focus) || !SDL_GetWindowPosition(focus, &x, &y) || origin.x != x || origin.y != y))
        return inside;

    // A cached paint can leave the root grid at its previous desktop origin after a move.
    unsigned char *grid = get_grid(window);
    SlatePoint old_origin, offset, dimensions;
    memcpy(&old_origin, grid + profile->grid_origin_offset, sizeof(old_origin));
    if (old_origin.x != origin.x || old_origin.y != origin.y) {
        memcpy(&offset, grid + profile->grid_offset_offset, sizeof(offset));
        memcpy(&dimensions, grid + profile->grid_dimensions_offset, sizeof(dimensions));
        set_area(grid, &origin, &dimensions, &offset);
    }
    return inside;
}
#endif

static void sync_toplevel_origin(SDL_Window *window)
{
    int x, y;
    if (!window || !SDL_GetBooleanProperty(SDL_GetWindowProperties(window), WAYLAND_TOPLEVEL, false) ||
        uses_local_mouse(window) ||
        (SDL_GetWindowFlags(window) & SDL_WINDOW_HIDDEN) ||
        !SDL_GetWindowPosition(window, &x, &y) || (x == 0 && y == 0))
        return;

    // shortcut: Unreal resets Slate's origin to zero on reshapes; repair it after the caller returns.
    SDL_Event moved = { .window = {
        .type = SDL_EVENT_WINDOW_MOVED,
        .windowID = SDL_GetWindowID(window),
        .data1 = x,
        .data2 = y,
    } };
    SDL_PushEvent(&moved);
}

SDL_Window *SDL_CreateWindowWithProperties(SDL_PropertiesID props)
{
    SDL_Window *(*create)(SDL_PropertiesID) =
        dlsym(RTLD_NEXT, "SDL_CreateWindowWithProperties");

    const char *driver = SDL_GetCurrentVideoDriver();

    // Unreal clears SDL's popup clamp so Slate can place menus per anchor; on Wayland that also
    // removes the compositor's slide request, so menus near a display edge are clipped.
    if (driver &&
        strcmp(driver, "wayland") == 0 &&
        !SDL_GetBooleanProperty(
            props,
            SDL_PROP_WINDOW_CREATE_CONSTRAIN_POPUP_BOOLEAN,
            true) &&
        (SDL_GetBooleanProperty(
             props,
             SDL_PROP_WINDOW_CREATE_MENU_BOOLEAN,
             false) ||
         SDL_GetBooleanProperty(
             props,
             SDL_PROP_WINDOW_CREATE_TOOLTIP_BOOLEAN,
             false)))
        SDL_SetBooleanProperty(
            props,
            SDL_PROP_WINDOW_CREATE_CONSTRAIN_POPUP_BOOLEAN,
            true);

    SDL_Window *window = create ? create(props) : NULL;

    if (driver && strcmp(driver, "wayland") == 0 && window)
        enable_tooltip_input(window);

    Dl_info provider;

    // Match creation size, not the size Hyprland may have configured by the time Slate measures the dialog.
    if (!window ||
        !dladdr((void *)create, &provider) ||
        !strstr(provider.dli_fname, "/libUnrealEditor-ApplicationCore.so") ||
        SDL_GetVersion() < SDL_VERSIONNUM(3, 0, 0))
        return window;

    if (!driver || strcmp(driver, "wayland") != 0)
        return window;

    const SDL_WindowFlags flags = SDL_GetWindowFlags(window);

    if ((flags & (SDL_WINDOW_VULKAN |
                  SDL_WINDOW_RESIZABLE |
                  SDL_WINDOW_TOOLTIP |
                  SDL_WINDOW_POPUP_MENU)) == SDL_WINDOW_VULKAN &&
        SDL_GetNumberProperty(
            props,
            SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER,
            0) == 1 &&
        SDL_GetNumberProperty(
            props,
            SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER,
            0) == 1)
        SDL_SetBooleanProperty(
            SDL_GetWindowProperties(window),
            AUTOSIZED_DIALOG,
            true);

    if ((flags & (SDL_WINDOW_VULKAN |
                  SDL_WINDOW_RESIZABLE |
                  SDL_WINDOW_TOOLTIP |
                  SDL_WINDOW_POPUP_MENU |
                  SDL_WINDOW_UTILITY |
                  SDL_WINDOW_MODAL)) == (SDL_WINDOW_VULKAN |
                                          SDL_WINDOW_RESIZABLE) &&
        SDL_GetWindowParent(window))
        SDL_SetBooleanProperty(
            SDL_GetWindowProperties(window),
            TOOLKIT_TOPLEVEL,
            true);

    if ((flags & SDL_WINDOW_VULKAN) && !is_popup(window))
        SDL_SetBooleanProperty(
            SDL_GetWindowProperties(window),
            WAYLAND_TOPLEVEL,
            true);

    return window;
}

bool SDL_SetWindowMinimumSize(SDL_Window *window, int w, int h)
{
    bool (*set_minimum)(SDL_Window *, int, int) =
        dlsym(RTLD_NEXT, "SDL_SetWindowMinimumSize");

    const int64_t floor =
        window ? SDL_GetNumberProperty(
                     SDL_GetWindowProperties(window),
                     TOOLKIT_MIN_SIZE,
                     0)
               : 0;

    // shortcut: a toolkit floor keeps the floating windows usable; drop it once Epic computes a real minimum.
    if (floor) {
        if (w < (int)(floor >> 32))
            w = (int)(floor >> 32);

        if (h < (int)(uint32_t)floor)
            h = (int)(uint32_t)floor;
    }

    return set_minimum && set_minimum(window, w, h);
}

bool SDL_ShowWindow(SDL_Window *window)
{
    bool (*show)(SDL_Window *) =
        dlsym(RTLD_NEXT, "SDL_ShowWindow");

    if (!show || !show(window))
        return false;

    sync_toplevel_origin(window);
    return true;
}

bool SDL_SetWindowSize(SDL_Window *window, int w, int h)
{
    bool (*resize)(SDL_Window *, int, int) =
        dlsym(RTLD_NEXT, "SDL_SetWindowSize");

    static _Thread_local bool setting_limits;

    // SDL's minimum/maximum setters call SDL_SetWindowSize again.
    Dl_info provider;

    if (!resize)
        return false;

    // Wayland floats these windows at their minimum size, so remember the size Slate asks for.
    if (window &&
        w > 1 &&
        h > 1 &&
        SDL_GetBooleanProperty(
            SDL_GetWindowProperties(window),
            TOOLKIT_TOPLEVEL,
            false) &&
        SDL_GetNumberProperty(
            SDL_GetWindowProperties(window),
            TOOLKIT_MIN_SIZE,
            0) == 0) {
        SDL_SetNumberProperty(
            SDL_GetWindowProperties(window),
            TOOLKIT_MIN_SIZE,
            ((int64_t)w << 32) | (uint32_t)h);
        SDL_SetWindowMinimumSize(window, w, h);
    }

    if (setting_limits)
        return resize(window, w, h);

    if (!window ||
        w <= 1 ||
        h <= 1 ||
        !dladdr((void *)resize, &provider) ||
        !strstr(provider.dli_fname, "/libUnrealEditor-ApplicationCore.so") ||
        !SDL_GetBooleanProperty(
            SDL_GetWindowProperties(window),
            AUTOSIZED_DIALOG,
            false))
        goto resize_window;

    int min_w;
    int min_h;
    int max_w;
    int max_h;

    if (!SDL_GetWindowMinimumSize(window, &min_w, &min_h) ||
        !SDL_GetWindowMaximumSize(window, &max_w, &max_h))
        goto resize_window;

    if (min_w == w &&
        min_h == h &&
        max_w == w &&
        max_h == h)
        goto resize_window;

    setting_limits = true;

    // shortcut: keep the affected window resizable in SDL but fixed by equal limits, until Epic ships the upstream SDL fix.
    const bool first_resize =
        !(SDL_GetWindowFlags(window) & SDL_WINDOW_RESIZABLE);

    const bool applied =
        SDL_SetWindowResizable(window, true) &&
        (((max_w == 0 || max_w >= w) &&
          (max_h == 0 || max_h >= h)) ||
         SDL_SetWindowMaximumSize(window, 0, 0)) &&
        SDL_SetWindowMinimumSize(window, w, h) &&
        SDL_SetWindowMaximumSize(window, w, h);

    setting_limits = false;

    if (applied && first_resize)
        fprintf(stderr,
                "UE Wayland dialog workaround: fixed bounds %dx%d\n",
                w,
                h);

resize_window:
    if (!resize(window, w, h))
        return false;
    sync_toplevel_origin(window);
    return true;
}

SDL_MouseButtonFlags SDL_GetGlobalMouseState(float *x, float *y)
{
    static SDL_MouseButtonFlags (*global_mouse_state)(float *, float *);

    if (!global_mouse_state)
        global_mouse_state =
            dlsym(RTLD_NEXT, "SDL_GetGlobalMouseState");

    if (!global_mouse_state) {
        if (x)
            *x = 0;

        if (y)
            *y = 0;

        return 0;
    }

    SDL_Window *focus = SDL_GetMouseFocus();

    // shortcut: parentless toasts can cache at (0,0); drop SDL's synthetic output origin until Slate and SDL agree.
    if (uses_local_mouse(focus))
        return SDL_GetMouseState(x, y);

    return global_mouse_state(x, y);
}

bool SDL_RaiseWindow(SDL_Window *window)
{
    bool (*raise_window)(SDL_Window *) = dlsym(RTLD_NEXT, "SDL_RaiseWindow");

    // Raising these notifications requests Wayland focus, which makes Unreal raise them again.
    if (uses_local_mouse(window))
        return true;

    return raise_window && raise_window(window);
}

bool SDL_SetWindowPosition(SDL_Window *window, int x, int y)
{
    static bool (*set_position)(SDL_Window *, int, int);

    if (!set_position)
        set_position = dlsym(RTLD_NEXT, "SDL_SetWindowPosition");

    if (!set_position)
        return false;

    SDL_PropertiesID props = is_popup(window) ? SDL_GetWindowProperties(window) : 0;
    if (props) {
        const Sint64 requested_x =
            SDL_GetNumberProperty(props, REQUESTED_X, INT64_MIN);
        const Sint64 requested_y =
            SDL_GetNumberProperty(props, REQUESTED_Y, INT64_MIN);

        // Fractional scale can make Unreal alternate a popup by one logical pixel.
        if (requested_x != INT64_MIN && requested_y != INT64_MIN) {
            const Sint64 dx = (Sint64)x - requested_x;
            const Sint64 dy = (Sint64)y - requested_y;
            if (dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1)
                return true;
        }
    }

    const bool moved = set_position(window, x, y);

    if (moved && is_popup(window)) {
        SDL_SetNumberProperty(props, REQUESTED_X, x);
        SDL_SetNumberProperty(props, REQUESTED_Y, y);
    } else if (x == 0 && y == 0) {
        // UE resets Slate's origin even when Wayland rejects the position request.
        sync_toplevel_origin(window);
    }

    return moved;
}

bool SDL_PollEvent(SDL_Event *event)
{
    static bool (*poll)(SDL_Event *);

    if (!poll)
        poll = dlsym(RTLD_NEXT, "SDL_PollEvent");

    if (!poll)
        return false;

    const bool has_event = poll(event);

    if (!has_event || event->type != SDL_EVENT_WINDOW_MOVED)
        return has_event;

    SDL_Window *window = SDL_GetWindowFromID(event->window.windowID);

    if (!is_popup(window))
        return true;

    SDL_PropertiesID props = SDL_GetWindowProperties(window);
    const Sint64 requested_x =
        SDL_GetNumberProperty(props, REQUESTED_X, INT64_MIN);
    const Sint64 requested_y =
        SDL_GetNumberProperty(props, REQUESTED_Y, INT64_MIN);

    if (requested_x == INT64_MIN || requested_y == INT64_MIN)
        return true;

    // Wayland popups round-trip their position through logical coordinates. At a
    // fractional display scale the report can arrive one pixel off, and Slate then
    // repositions the window every frame. Snap that rounding away; keep larger moves,
    // which are compositor slides at the display edge.
    const Sint64 dx = event->window.data1 - requested_x;
    const Sint64 dy = event->window.data2 - requested_y;

    if (dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1) {
        event->window.data1 = (Sint32)requested_x;
        event->window.data2 = (Sint32)requested_y;
    }

    return true;
}
