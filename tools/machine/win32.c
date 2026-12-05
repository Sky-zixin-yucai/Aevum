/*
 * 自造 RV32 机器的窗口外壳。
 *
 * 机器本体在 rv32.c，这里只做三件事：一块字符终端画布、一条把键盘
 * 送进 UART 收件箱的路、一个按帧推进机器的消息循环。没有网页，没有
 * 浏览器，双击就是一台能装 fortuna 的机器。
 *
 * 编译（Windows 本机 mingw，不走 WSL）：
 *   x86_64-w64-mingw32-gcc -O2 -std=c11 -Wall -Wextra -I tools/machine \
 *       tools/machine/rv32.c tools/machine/win32.c -o build/machine.exe \
 *       -lgdi32 -lcomdlg32 -lshell32 -mwindows
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rv32.h"

#define COLS 110
#define ROWS 30
#define STEPS_PER_TICK 40000
#define DEFAULT_ELF "dist\\fortuna-0.2.1-rv32.elf"

static struct machine g_m;
static int g_ready;

/* 字符网格。内核只吐 ASCII，一格一字节就够。 */
static char g_cell[ROWS][COLS];
static int g_row, g_col;

/* ANSI 解析：ESC [ ... 结束字节。终端只认清行、清屏、定位这几条。 */
enum { ESC_NONE, ESC_SEEN, ESC_CSI, ESC_OSC };
static int g_esc;
static char g_csi[24];
static int g_csi_len;

static HFONT g_font;
static int g_cw = 8;
static int g_lh = 18;
static int g_blink;
static int g_frames;
static int g_keys;
static unsigned long long g_steps;
extern unsigned long long g_traps;
static char g_path[MAX_PATH];
static HWND g_hwnd;

/* ------------------------------------------------------------------ */
/* 终端网格                                                            */
/* ------------------------------------------------------------------ */

static void grid_clear(void)
{
    memset(g_cell, ' ', sizeof(g_cell));
    g_row = 0;
    g_col = 0;
    g_esc = ESC_NONE;
}

static void grid_scroll(void)
{
    memmove(g_cell[0], g_cell[1], (size_t)(ROWS - 1) * COLS);
    memset(g_cell[ROWS - 1], ' ', COLS);
}

static void grid_put(char c)
{
    if (c == '\r') {
        g_col = 0;
        return;
    }
    if (c == '\n') {
        /* 终端的老规矩：换行顺带回车，内核只发 \n 也不会逐行右移。 */
        g_col = 0;
        g_row++;
        if (g_row >= ROWS) {
            grid_scroll();
            g_row = ROWS - 1;
        }
        return;
    }
    if (c == '\b') {
        if (g_col > 0)
            g_col--;
        return;
    }
    if (c == '\t') {
        g_col = (g_col + 8) & ~7;
        if (g_col >= COLS)
            g_col = COLS - 1;
        return;
    }
    if ((unsigned char)c < 0x20)
        return;

    if (g_col >= COLS) {
        g_col = 0;
        g_row++;
        if (g_row >= ROWS) {
            grid_scroll();
            g_row = ROWS - 1;
        }
    }
    g_cell[g_row][g_col++] = c;
}

static void grid_erase_line(void)
{
    if (g_row >= 0 && g_row < ROWS && g_col >= 0 && g_col < COLS)
        memset(&g_cell[g_row][g_col], ' ', (size_t)(COLS - g_col));
}

static void grid_csi(char final)
{
    int n = (g_csi_len > 0) ? atoi(g_csi) : 0;

    if (n <= 0)
        n = 1;
    switch (final) {
    case 'K':
        grid_erase_line();
        break;
    case 'J':
        if (n == 2 || n == 3)
            grid_clear();
        else
            grid_erase_line();
        break;
    case 'H':
    case 'f':
        g_row = 0;
        g_col = 0;
        break;
    case 'A':
        g_row -= n;
        if (g_row < 0)
            g_row = 0;
        break;
    case 'B':
        g_row += n;
        if (g_row >= ROWS)
            g_row = ROWS - 1;
        break;
    case 'C':
        g_col += n;
        if (g_col >= COLS)
            g_col = COLS - 1;
        break;
    case 'D':
        g_col -= n;
        if (g_col < 0)
            g_col = 0;
        break;
    default:
        /* 颜色、属性一律忽略：这台机器没有彩色终端。 */
        break;
    }
}

/* UART 出口：内核的每个字节都走这里。 */
static void uart_to_grid(uint8_t ch)
{
    char c = (char)ch;

    switch (g_esc) {
    case ESC_NONE:
        if (c == 0x1b)
            g_esc = ESC_SEEN;
        else
            grid_put(c);
        break;
    case ESC_SEEN:
        if (c == '[') {
            g_esc = ESC_CSI;
            g_csi_len = 0;
            g_csi[0] = 0;
        } else if (c == ']') {
            g_esc = ESC_OSC;
        } else {
            g_esc = ESC_NONE;
        }
        break;
    case ESC_CSI:
        if (c >= 0x40 && c <= 0x7e) {
            g_csi[g_csi_len] = 0;
            grid_csi(c);
            g_esc = ESC_NONE;
        } else if (g_csi_len < (int)sizeof(g_csi) - 1) {
            g_csi[g_csi_len++] = c;
        } else {
            g_esc = ESC_NONE;
        }
        break;
    case ESC_OSC:
        if (c == 7 || c == 0x1b)
            g_esc = ESC_NONE;
        break;
    default:
        g_esc = ESC_NONE;
        break;
    }
}

/* ------------------------------------------------------------------ */
/* 窗口                                                                */
/* ------------------------------------------------------------------ */

static void update_title(void)
{
    char buf[512];
    const char *name;

    if (!g_ready) {
        SetWindowTextA(g_hwnd, "Aevum RV32 - no kernel");
        return;
    }
    name = strrchr(g_path, '\\');
    name = name ? name + 1 : g_path;
    snprintf(buf, sizeof(buf), "Aevum RV32  -  %s  -  pc 0x%08x  uart %u",
             name, g_m.pc, g_m.uart_writes);
    SetWindowTextA(g_hwnd, buf);
}

static int load_kernel(const char *path)
{
    if (g_m.ram) {
        free(g_m.ram);
        g_m.ram = NULL;
    }
    machine_init(&g_m);
    if (!g_m.ram) {
        MessageBoxA(g_hwnd, "128 MiB 内存分配失败。", "Aevum RV32", MB_ICONERROR);
        g_ready = 0;
        return -1;
    }
    if (machine_load_elf(&g_m, path) != 0) {
        g_ready = 0;
        snprintf(g_path, sizeof(g_path), "%s", path);
        update_title();
        MessageBoxA(g_hwnd, "这个文件不是能加载的 RV32 ELF。", "Aevum RV32", MB_ICONERROR);
        return -1;
    }
    grid_clear();
    g_blink = 0;
    g_frames = 0;
    {
        char full[MAX_PATH];

        if (GetFullPathNameA(path, sizeof(full), full, NULL))
            snprintf(g_path, sizeof(g_path), "%s", full);
        else
            snprintf(g_path, sizeof(g_path), "%s", path);
    }
    g_ready = 1;
    update_title();
    InvalidateRect(g_hwnd, NULL, FALSE);
    return 0;
}

static void choose_kernel(void)
{
    OPENFILENAMEA ofn;
    char file[MAX_PATH];

    file[0] = 0;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = "RV32 ELF (*.elf)\0*.elf\0All files (*.*)\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = sizeof(file);
    ofn.lpstrTitle = "打开一个 RV32 内核";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;

    if (GetOpenFileNameA(&ofn))
        load_kernel(file);
}

static void paste_clipboard(void)
{
    HANDLE h;
    const char *p;

    if (!g_ready || !OpenClipboard(g_hwnd))
        return;
    h = GetClipboardData(CF_TEXT);
    if (h) {
        p = (const char *)GlobalLock(h);
        if (p) {
            while (*p)
                machine_push_rx(&g_m, (uint8_t)*p++);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
}

static void on_paint(HWND h)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT rc;
    HDC mem;
    HBITMAP bmp;
    HGDIOBJ old;
    HBRUSH bg;
    int r;

    GetClientRect(h, &rc);
    mem = CreateCompatibleDC(dc);
    bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    old = SelectObject(mem, bmp);

    bg = CreateSolidBrush(RGB(14, 16, 14));
    FillRect(mem, &rc, bg);
    DeleteObject(bg);

    SelectObject(mem, g_font);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, RGB(196, 224, 196));

    for (r = 0; r < ROWS; r++)
        TextOutA(mem, 0, r * g_lh, g_cell[r], COLS);

    if (g_blink) {
        RECT cr;

        cr.left = g_col * g_cw;
        cr.top = g_row * g_lh + g_lh * 3 / 4;
        cr.right = cr.left + g_cw;
        cr.bottom = g_row * g_lh + g_lh;
        bg = CreateSolidBrush(RGB(170, 216, 170));
        FillRect(mem, &cr, bg);
        DeleteObject(bg);
    }

    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(h, &ps);
}

static void make_font(void)
{
    /*
     * 字号和字宽都用逻辑像素写死：进程不声明 DPI 感知时，系统会把整套
     * 坐标等比放大，16 号 Consolas 的字宽正好是 9。自己去 GetDC(NULL)
     * 量反而拿到放大后的值，网格会稀得没法看。
     */
    g_font = CreateFontA(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, "Consolas");
    g_cw = 9;
    g_lh = 22;
}

static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        RECT wr, cr;
        int bw, bh;

        g_hwnd = h;
        SetTimer(h, 1, 16, NULL);
        DragAcceptFiles(h, TRUE);

        /*
         * 按实测边框把客户区收到正好 COLS x ROWS 格。AdjustWindowRect
         * 在不同 DPI 语境下算出来的值不可靠，实测最稳。
         */
        GetWindowRect(h, &wr);
        GetClientRect(h, &cr);
        bw = (wr.right - wr.left) - cr.right;
        bh = (wr.bottom - wr.top) - cr.bottom;
        SetWindowPos(h, NULL, 80, 60, COLS * g_cw + bw, ROWS * g_lh + bh,
                     SWP_NOZORDER);
        return 0;
    }

    case WM_TIMER:
        if (g_ready) {
            if (!g_m.halt) {
                int rc;

                g_steps += (unsigned long long)STEPS_PER_TICK;
                rc = machine_run(&g_m, STEPS_PER_TICK);
                if (rc != 0) {
                    char line[96];
                    const char *p;

                    snprintf(line, sizeof(line),
                             "\n[machine halted] pc=0x%08x uart=%u",
                             g_m.pc, g_m.uart_writes);
                    p = line;
                    while (*p)
                        uart_to_grid((uint8_t)*p++);
                }
            }
            if (++g_frames >= 25) {
                g_frames = 0;
                g_blink = !g_blink;
            }
            if ((g_frames & 7) == 0)
                update_title();
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;

    case WM_CHAR:
        if (g_ready) {
            uint32_t c = (uint32_t)wp;

            g_keys++;

            if (c == 10 || c == 13)
                machine_push_rx(&g_m, '\r');
            else if (c == 8 || c == 127)
                machine_push_rx(&g_m, 8);
            else if (c == 9)
                machine_push_rx(&g_m, '\t');
            else if (c == 3 || c == 4 || c == 26)
                machine_push_rx(&g_m, (uint8_t)c);
            else if (c >= 32 && c < 127)
                machine_push_rx(&g_m, (uint8_t)c);
        }
        return 0;

    case WM_KEYDOWN:
        if (wp == 'V' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            paste_clipboard();
            return 0;
        }
        if (wp == 'O' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            choose_kernel();
            return 0;
        }
        return 0;

    case WM_DROPFILES: {
        char file[MAX_PATH];

        if (DragQueryFileA((HDROP)wp, 0, file, sizeof(file)))
            load_kernel(file);
        DragFinish((HDROP)wp);
        return 0;
    }

    case WM_COMMAND:
        if (LOWORD(wp) == 1001)
            choose_kernel();
        else if (LOWORD(wp) == 1002)
            DestroyWindow(h);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        on_paint(h);
        return 0;

    case WM_DESTROY:
        if (g_m.ram)
            free(g_m.ram);
        g_m.ram = NULL;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show)
{
    WNDCLASSA wc;
    MSG msg;
    RECT rc;
    char path[MAX_PATH];

    (void)prev;

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = "AevumRv32Window";
    wc.hbrBackground = NULL;
    if (!RegisterClassA(&wc))
        return 1;

    /* 先把字宽量出来，窗口尺寸就按这个一次算准，不再二次校正。 */
    make_font();
    rc.left = 0;
    rc.top = 0;
    rc.right = COLS * g_cw;
    rc.bottom = ROWS * g_lh;
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);

    g_hwnd = CreateWindowA("AevumRv32Window", "Aevum RV32",
                           WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                           CW_USEDEFAULT, CW_USEDEFAULT,
                           rc.right - rc.left, rc.bottom - rc.top,
                           NULL, NULL, inst, NULL);
    if (!g_hwnd)
        return 1;

    ShowWindow(g_hwnd, SW_SHOWNORMAL);
    (void)show;

    machine_uart_hook = uart_to_grid;
    machine_init(&g_m);
    if (!g_m.ram) {
        MessageBoxA(g_hwnd, "128 MiB 内存分配失败。", "Aevum RV32", MB_ICONERROR);
        return 1;
    }
    grid_clear();

    /* 命令行给了就开它；否则找 exe 旁边的 dist；再不行让人挑。 */
    path[0] = 0;
    if (cmdline && *cmdline) {
        const char *p = cmdline;
        size_t n;

        while (*p == ' ' || *p == '"')
            p++;
        n = strlen(p);
        while (n > 0 && (p[n - 1] == '"' || p[n - 1] == ' '))
            n--;
        if (n < sizeof(path)) {
            memcpy(path, p, n);
            path[n] = 0;
        }
    }
    if (path[0] == 0) {
        GetModuleFileNameA(NULL, path, sizeof(path));
        {
            char *slash = strrchr(path, '\\');
            if (slash)
                *slash = 0;
        }
    }
    {
        char cand[MAX_PATH];
        const char *dirs[3] = { "", "..\\", "..\\..\\" };
        int i;

        snprintf(cand, sizeof(cand), "%s\\%s", path, DEFAULT_ELF);

        for (i = 0; i < 3; i++) {
            char alt[MAX_PATH];

            snprintf(alt, sizeof(alt), "%s%s%s", path, dirs[i], DEFAULT_ELF);
            if (GetFileAttributesA(alt) != INVALID_FILE_ATTRIBUTES) {
                snprintf(cand, sizeof(cand), "%s", alt);
                break;
            }
        }
        if (GetFileAttributesA(cand) != INVALID_FILE_ATTRIBUTES)
            load_kernel(cand);
        else
            choose_kernel();
    }

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return 0;
}
