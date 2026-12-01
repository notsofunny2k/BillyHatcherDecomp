// Win32 window + OpenGL context for the GX backend.
//
// The game renders into an offscreen framebuffer that plays the role of the
// EFB (640x480 times GX_SCALE, default 2). Presenting blits it to the window,
// scaled with the 4:3 aspect kept. Screenshots and EFB copies read from that
// framebuffer, so they work whatever the window size or whether it's covered.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>
#include <GL/gl.h>

#include "gx_internal.h"

#define GL_FRAMEBUFFER 0x8D40
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_STENCIL_ATTACHMENT 0x821A
#define GL_DEPTH24_STENCIL8 0x88F0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_RGBA8 0x8058

typedef void(APIENTRY* PFN_GenFramebuffers)(GLsizei, GLuint*);
typedef void(APIENTRY* PFN_BindFramebuffer)(GLenum, GLuint);
typedef void(APIENTRY* PFN_GenRenderbuffers)(GLsizei, GLuint*);
typedef void(APIENTRY* PFN_BindRenderbuffer)(GLenum, GLuint);
typedef void(APIENTRY* PFN_RenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
typedef void(APIENTRY* PFN_FramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
typedef GLenum(APIENTRY* PFN_CheckFramebufferStatus)(GLenum);
typedef void(APIENTRY* PFN_BlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
static PFN_GenFramebuffers p_GenFramebuffers;
static PFN_BindFramebuffer p_BindFramebuffer;
static PFN_GenRenderbuffers p_GenRenderbuffers;
static PFN_BindRenderbuffer p_BindRenderbuffer;
static PFN_RenderbufferStorage p_RenderbufferStorage;
static PFN_FramebufferRenderbuffer p_FramebufferRenderbuffer;
static PFN_CheckFramebufferStatus p_CheckFramebufferStatus;
static PFN_BlitFramebuffer p_BlitFramebuffer;

static HWND hwnd;
static HDC hdc;
static HGLRC glrc;
static int win_w = 640 * 2, win_h = 480 * 2;  // window client size
static int efb_w = 640 * 2, efb_h = 480 * 2;  // offscreen EFB size
static GLuint efb_fbo;
static int quit_requested;

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_CLOSE) fprintf(stderr, "gx: close requested from the window menu / Alt+F4\n");
        return DefWindowProcA(h, msg, wp, lp);
    case WM_CLOSE: quit_requested = 1; return 0;
    case WM_SIZE:  // a minimized window reports 0x0: keep the last real size
        if (wp != SIZE_MINIMIZED && LOWORD(lp) && HIWORD(lp)) { win_w = LOWORD(lp); win_h = HIWORD(lp); }
        return 0;
    default: return DefWindowProcA(h, msg, wp, lp);
    }
}

static int create_efb(void) {
#define LOADF(var, name) var = (void*)wglGetProcAddress(name); if (!var) return 0;
    LOADF(p_GenFramebuffers, "glGenFramebuffers")
    LOADF(p_BindFramebuffer, "glBindFramebuffer")
    LOADF(p_GenRenderbuffers, "glGenRenderbuffers")
    LOADF(p_BindRenderbuffer, "glBindRenderbuffer")
    LOADF(p_RenderbufferStorage, "glRenderbufferStorage")
    LOADF(p_FramebufferRenderbuffer, "glFramebufferRenderbuffer")
    LOADF(p_CheckFramebufferStatus, "glCheckFramebufferStatus")
    LOADF(p_BlitFramebuffer, "glBlitFramebuffer")
#undef LOADF
    GLuint rb[2];
    p_GenFramebuffers(1, &efb_fbo);
    p_GenRenderbuffers(2, rb);
    p_BindRenderbuffer(GL_RENDERBUFFER, rb[0]);
    p_RenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, efb_w, efb_h);
    p_BindRenderbuffer(GL_RENDERBUFFER, rb[1]);
    p_RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, efb_w, efb_h);
    p_BindFramebuffer(GL_FRAMEBUFFER, efb_fbo);
    p_FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[0]);
    p_FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb[1]);
    if (p_CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        p_BindFramebuffer(GL_FRAMEBUFFER, 0);
        return 0;
    }
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    return 1;
}

int gx_win_open(void) {
    if (hwnd) return 1;
    int scale = getenv("GX_SCALE") ? atoi(getenv("GX_SCALE")) : 2;
    if (scale < 1 || scale > 8) scale = 2;
    efb_w = 640 * scale;
    efb_h = 480 * scale;
    WNDCLASSA wc = {0};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = "BillyHatcherRecomp";
    RegisterClassA(&wc);
    RECT r = {0, 0, win_w, win_h};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    hwnd = CreateWindowA(wc.lpszClassName, "Billy Hatcher (recomp)", WS_OVERLAPPEDWINDOW,
                         CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL,
                         wc.hInstance, NULL);
    if (!hwnd) return 0;
    // GX_WINDOW=background: minimized, no focus; GX_WINDOW=noactivate: visible, no focus
    const char* mode = getenv("GX_WINDOW");
    int show = SW_SHOW;
    if (mode && !strcmp(mode, "background")) show = SW_SHOWMINNOACTIVE;
    if (mode && !strcmp(mode, "noactivate")) show = SW_SHOWNOACTIVATE;
    ShowWindow(hwnd, show);
    hdc = GetDC(hwnd);
    PIXELFORMATDESCRIPTOR pfd = {sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
                                 PFD_TYPE_RGBA, 32, 0, 0, 0, 0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 24, 8, 0,
                                 PFD_MAIN_PLANE, 0, 0, 0, 0};
    int pf = ChoosePixelFormat(hdc, &pfd);
    SetPixelFormat(hdc, pf, &pfd);
    glrc = wglCreateContext(hdc);
    wglMakeCurrent(hdc, glrc);
    fprintf(stderr, "gx: OpenGL %s (%s)\n", (const char*)glGetString(GL_VERSION),
            (const char*)glGetString(GL_RENDERER));
    if (!create_efb()) {
        fprintf(stderr, "gx: no framebuffer objects, rendering straight to the window\n");
        efb_fbo = 0;
        efb_w = win_w;
        efb_h = win_h;
    }
    return 1;
}

void gx_win_pump(void) {
    MSG m;
    while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    if (quit_requested) {
        fprintf(stderr, "boot: window closed\n");
        boot_print_stats();
        ExitProcess(0);
    }
}

// Size of the render target (the EFB), which all GX coordinates scale to.
void gx_win_size(int* w, int* h) { *w = efb_w; *h = efb_h; }

// Keyboard input is only read while the game window is in front.
int input_window_focused(void) { return hwnd && GetForegroundWindow() == hwnd; }

void gx_win_present(void) {
    if (efb_fbo) {
        // letterbox to 4:3 inside the window
        int dw = win_w, dh = win_w * 3 / 4;
        if (dh > win_h) { dh = win_h; dw = win_h * 4 / 3; }
        int dx = (win_w - dw) / 2, dy = (win_h - dh) / 2;
        glDisable(GL_SCISSOR_TEST);
        p_BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glViewport(0, 0, win_w, win_h);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        p_BindFramebuffer(GL_READ_FRAMEBUFFER, efb_fbo);
        p_BlitFramebuffer(0, 0, efb_w, efb_h, dx, dy, dx + dw, dy + dh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        SwapBuffers(hdc);
        p_BindFramebuffer(GL_FRAMEBUFFER, efb_fbo);
    } else {
        SwapBuffers(hdc);
    }
    gx_win_pump();
}

// Saves the current EFB contents as a BMP.
void gx_win_screenshot(const char* path) {
    int w = efb_w, h = efb_h;
    unsigned char* px = (unsigned char*)malloc((size_t)w * h * 3);
    if (!px) return;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    if (!efb_fbo) glReadBuffer(GL_BACK);
    glReadPixels(0, 0, w, h, GL_BGR_EXT, GL_UNSIGNED_BYTE, px);
    FILE* f = fopen(path, "wb");
    if (f) {
        int row = (w * 3 + 3) & ~3, size = 54 + row * h;
        unsigned char hdr[54] = {'B', 'M'};
        *(int*)(hdr + 2) = size; *(int*)(hdr + 10) = 54; *(int*)(hdr + 14) = 40;
        *(int*)(hdr + 18) = w; *(int*)(hdr + 22) = h; *(short*)(hdr + 26) = 1; *(short*)(hdr + 28) = 24;
        fwrite(hdr, 1, 54, f);
        unsigned char pad[3] = {0};
        for (int y = 0; y < h; y++) {
            fwrite(px + (size_t)y * w * 3, 1, (size_t)w * 3, f);
            fwrite(pad, 1, (size_t)(row - w * 3), f);
        }
        fclose(f);
    }
    free(px);
}
