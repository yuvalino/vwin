/* State shared between vwin's launcher (Python) and the DLL loaded into the program.
 * Fixed layout: only 32- and 64-bit integers, naturally aligned. */
#ifndef VWIN_H
#define VWIN_H
#include <stdint.h>

#define VWIN_MAGIC        0x4E495756u /* "VWIN" */
#define VWIN_VERSION      3u

#define VWIN_POINTER      0x1u
#define VWIN_KEEP_ACTIVE  0x2u
#define VWIN_FOCUS        0x4u
#define VWIN_FRAMES       0x8u

/* frames_state bits */
#define VWIN_FR_READY     0x1u        /* setup finished (look at frames_error) */
#define VWIN_FR_HOOKED    0x2u        /* Present is hooked */
#define VWIN_FR_SEEN      0x4u        /* the program has presented at least once */

typedef struct VwinState {
    uint32_t magic;
    uint32_t version;
    uint32_t flags;               /* written by the launcher before load */
    uint32_t loaded;              /* set to 1 by the DLL once hooks are in */
    int32_t  hooks_installed;
    int32_t  hooks_failed;
    int32_t  set_pos_blocked;     /* pointer moves swallowed */
    int32_t  clip_blocked;        /* pointer confinements swallowed */
    int32_t  get_pos_faked;       /* pointer reads answered virtually */
    int32_t  show_cursor_blocked; /* show/hide/restyle cursor calls swallowed */
    int32_t  deactivations_swallowed;
    int32_t  activations_sent;
    int32_t  windows_adopted;
    int32_t  focus_faked;         /* focus questions answered virtually */
    int32_t  focus_blocked;       /* take-focus/foreground/capture calls swallowed */
    int32_t  virt_set;            /* 1 once the process has set its pointer */
    int32_t  virt_x, virt_y;
    int32_t  clip_set;            /* 1 while the process believes it is confined */
    int32_t  clip_l, clip_t, clip_r, clip_b;
    uint64_t main_hwnd;

    /* ---- frames (VWIN_FRAMES) ------------------------------------------- */
    uint32_t frames_state;        /* VWIN_FR_* */
    uint32_t frames_error;        /* HRESULT of a failed setup, 0 when fine */
    volatile int32_t frame_request;   /* a reader increments it to ask for a frame */
    volatile int32_t frame_served;    /* set to frame_request once that frame is stored */
    volatile int32_t frame_seq;       /* odd while a frame is being written */
    uint32_t frame_gen;           /* pixels are in "Local\vwin-frame-<pid>-<gen>" */
    uint32_t frame_capacity;      /* size of that mapping in bytes */
    uint32_t frame_width, frame_height, frame_stride, frame_format; /* DXGI_FORMAT */
    uint32_t frame_capture_error; /* HRESULT of the last failed copy, 0 when fine */
    uint32_t frame_capture_us;    /* how long the last copy took */
    uint32_t frame_captures;      /* frames copied so far */
    uint32_t frame_presents;      /* frames the program has presented so far */
    uint32_t frame_swap_chains;   /* swap chain types hooked */
    uint64_t frame_number;        /* frame_presents when the stored frame was copied */
} VwinState;

extern VwinState *g;

void frames_install(void);

#endif
