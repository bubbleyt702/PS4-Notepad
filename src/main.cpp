// PS4 Notepad - Phase 1 core editor
// Uses the OpenOrbis SDL2/FreeType integration as its PS4 platform foundation.
// Copyright (C) 2026 bubbleyt702
// SPDX-License-Identifier: GPL-3.0-or-later

#include <SDL2/SDL.h>
#include <orbis/Sysmodule.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include <orbis/libkernel.h>
#include <orbis/_types/keyboard.h>
#include <proto-include.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <vector>

static const int SCREEN_W = 1920;
static const int SCREEN_H = 1080;
static const int WINDOW_W = 1280;
static const int WINDOW_H = 720;
static const char *DATA_DIR = "/data/PS4-Notepad";
static const char *FONT_PATH = "/app0/assets/fonts/VeraMono.ttf";
static const size_t MAX_DOCUMENT_BYTES = 4 * 1024 * 1024;

static SDL_Window *gWindow = NULL;
static SDL_Renderer *gRenderer = NULL;
static FT_Library gFt = NULL;
static FT_Face gFont = NULL;

static std::string gDocument;
static std::string gCurrentPath;
static std::string gClipboard;
static std::string gStatus = "Ready";
static std::string gPathInput;
static size_t gCursor = 0;
static size_t gSelectionAnchor = (size_t)-1;
static bool gModified = false;
static bool gRunning = true;

enum DialogMode { DIALOG_NONE, DIALOG_OPEN, DIALOG_SAVE, DIALOG_CONFIRM };
enum PendingAction { ACTION_NONE, ACTION_NEW, ACTION_OPEN, ACTION_EXIT };
static DialogMode gDialog = DIALOG_NONE;
static PendingAction gPendingAction = ACTION_NONE;
static std::string gPendingPath;
static int gDialogChoice = 0;
static int gToolbarFocus = 0;
static int gScrollLine = 0;
typedef int32_t (*KeyboardInitFn)(void);
typedef int32_t (*KeyboardOpenFn)(int32_t, int32_t, int32_t, void *);
typedef int32_t (*KeyboardReadFn)(int32_t, OrbisKeyboardData *);
static KeyboardInitFn gKeyboardInit = NULL;
static KeyboardOpenFn gKeyboardOpen = NULL;
static KeyboardReadFn gKeyboardRead = NULL;
static int gKeyboardHandle = -1;
static uint16_t gPreviousKeys[32] = {};
static unsigned int gPreviousKeyCount = 0;

struct Color { Uint8 r, g, b, a; };
static const Color C_BG       = { 18, 22, 30, 255 };
static const Color C_PANEL    = { 27, 33, 44, 255 };
static const Color C_PANEL2   = { 35, 43, 56, 255 };
static const Color C_TEXT     = { 229, 235, 243, 255 };
static const Color C_MUTED    = { 139, 151, 169, 255 };
static const Color C_ACCENT   = { 83, 153, 232, 255 };
static const Color C_SELECT   = { 47, 91, 143, 255 };
static const Color C_BORDER   = { 58, 69, 86, 255 };
static const Color C_WARNING  = { 235, 177, 82, 255 };

static void setColor(Color c) {
    SDL_SetRenderDrawColor(gRenderer, c.r, c.g, c.b, c.a);
}
static void fillRect(int x, int y, int w, int h, Color c) {
    SDL_Rect r = { x, y, w, h };
    setColor(c);
    SDL_RenderFillRect(gRenderer, &r);
}
static void strokeRect(int x, int y, int w, int h, Color c) {
    SDL_Rect r = { x, y, w, h };
    setColor(c);
    SDL_RenderDrawRect(gRenderer, &r);
}

// Returns the byte length of the UTF-8 code point beginning at pos.
static size_t utf8Length(const std::string &s, size_t pos) {
    if (pos >= s.size()) return 0;
    unsigned char c = (unsigned char)s[pos];
    if ((c & 0x80) == 0) return 1;
    if ((c & 0xE0) == 0xC0 && pos + 1 < s.size()) return 2;
    if ((c & 0xF0) == 0xE0 && pos + 2 < s.size()) return 3;
    if ((c & 0xF8) == 0xF0 && pos + 3 < s.size()) return 4;
    return 1;
}
static unsigned int decodeUtf8(const std::string &s, size_t pos, size_t *length) {
    *length = utf8Length(s, pos);
    if (*length == 0) return 0;
    const unsigned char *p = (const unsigned char *)s.data() + pos;
    if (*length == 1) return p[0];
    if (*length == 2) return ((p[0] & 0x1F) << 6) | (p[1] & 0x3F);
    if (*length == 3) return ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    return ((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
}
static size_t previousCodepoint(const std::string &s, size_t pos) {
    if (pos == 0) return 0;
    --pos;
    while (pos > 0 && (((unsigned char)s[pos] & 0xC0) == 0x80)) --pos;
    return pos;
}
static size_t nextCodepoint(const std::string &s, size_t pos) {
    if (pos >= s.size()) return s.size();
    return std::min(s.size(), pos + utf8Length(s, pos));
}

// Cache rasterized glyph textures. The old implementation issued one
// SDL_RenderDrawPoint call for every visible glyph pixel on every frame.
struct CachedGlyph {
    unsigned int codepoint;
    SDL_Texture *texture;
    int width, height, left, top, advance;
    bool ready;
};
static CachedGlyph gAsciiGlyphs[128] = {};
static CachedGlyph gUnicodeGlyphs[128] = {};
static unsigned int gUnicodeGlyphNext = 0;

static CachedGlyph *getGlyph(unsigned int cp) {
    if (!gFont) return NULL;
    CachedGlyph *entry = NULL;
    if (cp < 128) {
        entry = &gAsciiGlyphs[cp];
    } else {
        for (unsigned int i = 0; i < 128; ++i) {
            if (gUnicodeGlyphs[i].ready && gUnicodeGlyphs[i].codepoint == cp) {
                entry = &gUnicodeGlyphs[i];
                break;
            }
        }
        if (!entry) {
            entry = &gUnicodeGlyphs[gUnicodeGlyphNext++ % 128];
            if (entry->texture) SDL_DestroyTexture(entry->texture);
            *entry = {};
            entry->codepoint = cp;
        }
    }
    if (entry->ready) return entry;

    if (FT_Load_Char(gFont, cp, FT_LOAD_RENDER) != 0) {
        cp = '?';
        entry = &gAsciiGlyphs[cp];
        if (entry->ready) return entry;
        if (FT_Load_Char(gFont, cp, FT_LOAD_RENDER) != 0) return NULL;
    }

    FT_GlyphSlot slot = gFont->glyph;
    FT_Bitmap &bm = slot->bitmap;
    entry->codepoint = cp;
    entry->width = (int)bm.width;
    entry->height = (int)bm.rows;
    entry->left = slot->bitmap_left;
    entry->top = slot->bitmap_top;
    entry->advance = (int)(slot->advance.x >> 6);
    entry->ready = true;

    if (bm.width > 0 && bm.rows > 0) {
        SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(
            0, (int)bm.width, (int)bm.rows, 32, SDL_PIXELFORMAT_ARGB8888);
        if (!surface) return entry;
        if (SDL_LockSurface(surface) == 0) {
            for (unsigned int row = 0; row < bm.rows; ++row) {
                const unsigned char *line = bm.pitch >= 0
                    ? bm.buffer + row * (unsigned int)bm.pitch
                    : bm.buffer + (bm.rows - 1 - row) * (unsigned int)(-bm.pitch);
                Uint32 *dst = (Uint32 *)((unsigned char *)surface->pixels + row * surface->pitch);
                for (unsigned int col = 0; col < bm.width; ++col) {
                    unsigned char coverage = 0;
                    if (bm.pixel_mode == FT_PIXEL_MODE_GRAY) {
                        coverage = line[col];
                        if (bm.num_grays > 1 && bm.num_grays != 256)
                            coverage = (unsigned char)((unsigned int)coverage * 255u / (bm.num_grays - 1));
                    } else if (bm.pixel_mode == FT_PIXEL_MODE_MONO) {
                        coverage = (line[col >> 3] & (0x80u >> (col & 7))) ? 255 : 0;
                    }
                    dst[col] = SDL_MapRGBA(surface->format, 255, 255, 255, coverage);
                }
            }
            SDL_UnlockSurface(surface);
            entry->texture = SDL_CreateTextureFromSurface(gRenderer, surface);
            if (entry->texture)
                SDL_SetTextureBlendMode(entry->texture, SDL_BLENDMODE_BLEND);
        }
        SDL_FreeSurface(surface);
    }
    return entry;
}

static void clearGlyphCache() {
    for (unsigned int i = 0; i < 128; ++i) {
        if (gAsciiGlyphs[i].texture) SDL_DestroyTexture(gAsciiGlyphs[i].texture);
        if (gUnicodeGlyphs[i].texture) SDL_DestroyTexture(gUnicodeGlyphs[i].texture);
        gAsciiGlyphs[i] = {};
        gUnicodeGlyphs[i] = {};
    }
}

static void drawGlyph(unsigned int cp, int x, int baseline, Color color) {
    CachedGlyph *glyph = getGlyph(cp);
    if (!glyph || !glyph->texture) return;
    SDL_SetTextureColorMod(glyph->texture, color.r, color.g, color.b);
    SDL_SetTextureAlphaMod(glyph->texture, color.a);
    SDL_Rect dst = { x + glyph->left, baseline - glyph->top, glyph->width, glyph->height };
    SDL_RenderCopy(gRenderer, glyph->texture, NULL, &dst);
}
static int glyphAdvance(unsigned int cp) {
    CachedGlyph *glyph = getGlyph(cp);
    return glyph ? std::max(1, glyph->advance) : 12;
}
static void drawText(const std::string &text, int x, int y, Color color, int maxWidth = 0) {
    int startX = x;
    int baseline = y + 22;
    for (size_t i = 0; i < text.size();) {
        size_t n = 0;
        unsigned int cp = decodeUtf8(text, i, &n);
        if (cp == '\n') { x = startX; baseline += 28; i += n; continue; }
        int advance = glyphAdvance(cp);
        if (maxWidth > 0 && x + advance > startX + maxWidth) break;
        drawGlyph(cp, x, baseline, color);
        x += advance;
        i += n;
    }
}

static bool hasSelection() {
    return gSelectionAnchor != (size_t)-1 && gSelectionAnchor != gCursor;
}
static void selectionRange(size_t *a, size_t *b) {
    *a = std::min(gSelectionAnchor, gCursor);
    *b = std::max(gSelectionAnchor, gCursor);
}
static void clearSelection() { gSelectionAnchor = (size_t)-1; }
static void deleteSelection() {
    if (!hasSelection()) { clearSelection(); return; }
    size_t a, b;
    selectionRange(&a, &b);
    gDocument.erase(a, b - a);
    gCursor = a;
    clearSelection();
    gModified = true;
}
static void insertText(const std::string &text) {
    if (text.empty()) return;
    deleteSelection();
    if (gDocument.size() + text.size() > MAX_DOCUMENT_BYTES) {
        gStatus = "Document limit reached (4 MiB)";
        return;
    }
    gDocument.insert(gCursor, text);
    gCursor += text.size();
    gModified = true;
}
static void moveCursor(size_t pos, bool extend) {
    pos = std::min(pos, gDocument.size());
    if (extend) {
        if (gSelectionAnchor == (size_t)-1) gSelectionAnchor = gCursor;
    } else clearSelection();
    gCursor = pos;
}
static size_t lineStart(size_t pos) {
    while (pos > 0 && gDocument[pos - 1] != '\n') --pos;
    return pos;
}
static size_t lineEnd(size_t pos) {
    while (pos < gDocument.size() && gDocument[pos] != '\n') ++pos;
    return pos;
}
static void moveVertical(bool down, bool extend) {
    size_t start = lineStart(gCursor);
    size_t column = 0;
    for (size_t p = start; p < gCursor; p = nextCodepoint(gDocument, p)) ++column;
    if (down) {
        size_t end = lineEnd(gCursor);
        if (end >= gDocument.size()) return;
        size_t target = end + 1;
        size_t targetEnd = lineEnd(target);
        while (column > 0 && target < targetEnd) {
            target = nextCodepoint(gDocument, target);
            --column;
        }
        moveCursor(target, extend);
    } else {
        if (start == 0) return;
        size_t previousEnd = start - 1;
        size_t target = lineStart(previousEnd);
        while (column > 0 && target < previousEnd) {
            target = nextCodepoint(gDocument, target);
            --column;
        }
        moveCursor(target, extend);
    }
}
static void backspace() {
    if (hasSelection()) { deleteSelection(); return; }
    if (gCursor == 0) return;
    size_t p = previousCodepoint(gDocument, gCursor);
    gDocument.erase(p, gCursor - p);
    gCursor = p;
    gModified = true;
}
static void deleteForward() {
    if (hasSelection()) { deleteSelection(); return; }
    if (gCursor >= gDocument.size()) return;
    size_t n = nextCodepoint(gDocument, gCursor);
    gDocument.erase(gCursor, n - gCursor);
    gModified = true;
}

static std::string resolvePath(const std::string &input, bool save) {
    if (input.empty()) return "";
    std::string path = input;
    if (path[0] != '/') path = std::string(DATA_DIR) + "/" + path;
    if (save) {
        size_t slash = path.find_last_of('/');
        size_t dot = path.find_last_of('.');
        if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) path += ".txt";
    }
    return path;
}
static bool saveToPath(const std::string &path) {
    if (path.empty()) { gStatus = "A filename is required"; return false; }
    mkdir(DATA_DIR, 0777);
    std::ofstream file(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!file) { gStatus = "Cannot write: " + path; return false; }
    file.write(gDocument.data(), (std::streamsize)gDocument.size());
    if (!file.good()) { gStatus = "Save failed"; return false; }
    gCurrentPath = path;
    gModified = false;
    gStatus = "Saved: " + path;
    return true;
}
static bool saveDocument() {
    if (gCurrentPath.empty()) {
        gPathInput = "Untitled.txt";
        gDialog = DIALOG_SAVE;
        return false;
    }
    return saveToPath(gCurrentPath);
}
static bool openPath(const std::string &input) {
    std::string path = resolvePath(input, false);
    if (path.empty()) { gStatus = "No file selected"; return false; }
    std::ifstream file(path.c_str(), std::ios::binary);
    if (!file) { gStatus = "Cannot open: " + path; return false; }
    std::string contents((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (contents.size() > MAX_DOCUMENT_BYTES) {
        gStatus = "File is larger than the 4 MiB Phase 1 limit";
        return false;
    }
    gDocument.swap(contents);
    gCurrentPath = path;
    gCursor = 0;
    gScrollLine = 0;
    clearSelection();
    gModified = false;
    gStatus = "Opened: " + path;
    return true;
}
static void performPendingAction();
static void requestAction(PendingAction action) {
    if (gModified) {
        gPendingAction = action;
        gDialogChoice = 0;
        gDialog = DIALOG_CONFIRM;
        return;
    }
    gPendingAction = action;
    performPendingAction();
}
static void performPendingAction() {
    PendingAction action = gPendingAction;
    gPendingAction = ACTION_NONE;
    if (action == ACTION_NEW) {
        gDocument.clear(); gCurrentPath.clear(); gCursor = 0; gScrollLine = 0;
        clearSelection(); gModified = false; gStatus = "New document";
    } else if (action == ACTION_OPEN) {
        openPath(gPendingPath);
        gPendingPath.clear();
    } else if (action == ACTION_EXIT) {
        gRunning = false;
    }
}
static void beginOpenDialog() {
    gPathInput.clear();
    gDialog = DIALOG_OPEN;
    gStatus = "Enter a file path or a filename in the Notepad folder";
}
static void beginSaveAsDialog() {
    gPathInput = gCurrentPath.empty() ? "Untitled.txt" : gCurrentPath;
    if (gPathInput.find(DATA_DIR) == 0)
        gPathInput = gPathInput.substr(std::strlen(DATA_DIR) + 1);
    gDialog = DIALOG_SAVE;
}
static void acceptPathDialog() {
    if (gDialog == DIALOG_OPEN) {
        gPendingPath = gPathInput;
        gDialog = DIALOG_NONE;
        requestAction(ACTION_OPEN);
    } else if (gDialog == DIALOG_SAVE) {
        std::string path = resolvePath(gPathInput, true);
        if (saveToPath(path)) {
            gDialog = DIALOG_NONE;
            if (gPendingAction != ACTION_NONE) performPendingAction();
        }
    }
}
static void confirmChoice() {
    if (gDialogChoice == 0) {
        PendingAction action = gPendingAction;
        if (gCurrentPath.empty()) {
            beginSaveAsDialog();
            gPendingAction = action;
        } else if (saveDocument()) {
            gDialog = DIALOG_NONE;
            performPendingAction();
        }
    } else if (gDialogChoice == 1) {
        gModified = false;
        gDialog = DIALOG_NONE;
        performPendingAction();
    } else {
        gDialog = DIALOG_NONE;
        gPendingAction = ACTION_NONE;
        gPendingPath.clear();
        gStatus = "Action cancelled";
    }
}

static void drawButton(int x, int y, int w, const std::string &label, bool focused) {
    fillRect(x, y, w, 54, focused ? C_SELECT : C_PANEL2);
    strokeRect(x, y, w, 54, focused ? C_ACCENT : C_BORDER);
    drawText(label, x + 16, y + 14, C_TEXT, w - 24);
}
static void drawEditor() {
    const int left = 48, top = 150, width = 1824, height = 830;
    fillRect(left, top, width, height, Color{ 14, 18, 25, 255 });
    strokeRect(left, top, width, height, C_BORDER);

    const int lineHeight = 30;
    const int firstX = left + 24;
    const int right = left + width - 24;
    const int bottom = top + height - 12;
    const int visibleLines = (height - 40) / lineHeight;

    // First pass: locate the cursor in wrapped visual lines and keep it visible.
    int logicalLine = 0;
    int logicalX = firstX;
    int cursorLine = 0;
    for (size_t i = 0; i < gDocument.size();) {
        size_t n = 0;
        unsigned int cp = decodeUtf8(gDocument, i, &n);
        if (cp == '\n') {
            if (i == gCursor) cursorLine = logicalLine;
            ++logicalLine;
            logicalX = firstX;
            i += n;
            continue;
        }
        int advance = std::max(1, glyphAdvance(cp));
        if (logicalX + advance > right) {
            ++logicalLine;
            logicalX = firstX;
        }
        if (i == gCursor) cursorLine = logicalLine;
        logicalX += advance;
        i += n;
    }
    if (gCursor == gDocument.size()) cursorLine = logicalLine;
    if (cursorLine < gScrollLine) gScrollLine = cursorLine;
    if (cursorLine >= gScrollLine + visibleLines)
        gScrollLine = cursorLine - visibleLines + 1;

    int x = firstX;
    int y = top + 20;
    int cursorX = -1;
    int cursorY = y;
    logicalLine = 0;

    SDL_Rect clip = { left + 2, top + 2, width - 4, height - 4 };
    SDL_RenderSetClipRect(gRenderer, &clip);

    for (size_t i = 0; i < gDocument.size();) {
        size_t n = 0;
        unsigned int cp = decodeUtf8(gDocument, i, &n);
        if (cp == '\n') {
            if (i == gCursor) { cursorX = x; cursorY = y; }
            x = firstX;
            ++logicalLine;
            y = top + 20 + (logicalLine - gScrollLine) * lineHeight;
            i += n;
            continue;
        }
        int advance = std::max(1, glyphAdvance(cp));
        if (x + advance > right) {
            x = firstX;
            ++logicalLine;
            y = top + 20 + (logicalLine - gScrollLine) * lineHeight;
        }
        if (i == gCursor) { cursorX = x; cursorY = y; }

        if (y + lineHeight >= top && y < bottom) {
            bool selected = false;
            if (hasSelection()) {
                size_t a, b;
                selectionRange(&a, &b);
                selected = i >= a && i < b;
            }
            if (selected) fillRect(x, y - 2, advance, lineHeight, C_SELECT);
            drawGlyph(cp, x, y + 22, C_TEXT);
        }
        x += advance;
        i += n;
    }
    if (gCursor == gDocument.size()) { cursorX = x; cursorY = y; }
    if (cursorX >= 0 && cursorY + lineHeight >= top && cursorY < bottom) {
        setColor(C_ACCENT);
        SDL_RenderDrawLine(gRenderer, cursorX, cursorY - 1, cursorX, cursorY + 25);
    }
    SDL_RenderSetClipRect(gRenderer, NULL);
}
static void drawDialog() {
    fillRect(0, 0, SCREEN_W, SCREEN_H, Color{ 0, 0, 0, 155 });
    int x = 470, y = 360, w = 980, h = 350;
    fillRect(x, y, w, h, C_PANEL);
    strokeRect(x, y, w, h, C_ACCENT);
    if (gDialog == DIALOG_OPEN || gDialog == DIALOG_SAVE) {
        drawText(gDialog == DIALOG_OPEN ? "Open text document" : "Save document as", x + 36, y + 28, C_TEXT);
        drawText(gDialog == DIALOG_OPEN
            ? "Enter an absolute path, or a filename inside /data/PS4-Notepad:"
            : "Enter a filename (saved in /data/PS4-Notepad) or an absolute path:", x + 36, y + 82, C_MUTED);
        fillRect(x + 36, y + 145, w - 72, 64, Color{ 12, 16, 22, 255 });
        strokeRect(x + 36, y + 145, w - 72, 64, C_ACCENT);
        drawText(gPathInput + "_", x + 54, y + 164, C_TEXT, w - 110);
        drawText("ENTER: confirm     ESC: cancel", x + 36, y + 250, C_MUTED);
    } else if (gDialog == DIALOG_CONFIRM) {
        drawText("Unsaved changes", x + 36, y + 28, C_TEXT);
        drawText("Save your changes before continuing?", x + 36, y + 94, C_MUTED);
        drawButton(x + 36, y + 190, 260, "Save", gDialogChoice == 0);
        drawButton(x + 360, y + 190, 260, "Discard", gDialogChoice == 1);
        drawButton(x + 684, y + 190, 260, "Cancel", gDialogChoice == 2);
        drawText("LEFT / RIGHT: choose     ENTER: confirm", x + 36, y + 275, C_MUTED);
    }
}
static void renderFrame() {
    setColor(C_BG);
    SDL_RenderClear(gRenderer);
    fillRect(0, 0, SCREEN_W, 112, C_PANEL);
    drawText("PS4 NOTEPAD", 48, 28, C_TEXT);
    drawText(gCurrentPath.empty() ? "Untitled.txt" : gCurrentPath, 350, 30, C_MUTED, 900);
    if (gModified) drawText("*", 1290, 30, C_WARNING);
    const char *labels[] = { "New", "Open", "Save", "Save As" };
    for (int i = 0; i < 4; ++i) drawButton(48 + i * 176, 88, 156, labels[i], gDialog == DIALOG_NONE && gToolbarFocus == i);
    drawEditor();
    fillRect(0, 1000, SCREEN_W, 80, C_PANEL);
    drawText(gStatus, 48, 1024, C_MUTED, 1400);
    drawText("USB keyboard: Ctrl+N/O/S, Ctrl+A/C/V, arrows, Shift+arrows", 48, 1050, C_MUTED, 1600);
    if (gDialog != DIALOG_NONE) drawDialog();
    // SDL software renderer presents the frame through SDL_RenderPresent.
    SDL_RenderPresent(gRenderer);
}

static void toolbarAction(int index) {
    if (index == 0) requestAction(ACTION_NEW);
    else if (index == 1) beginOpenDialog();
    else if (index == 2) {
        if (gCurrentPath.empty()) beginSaveAsDialog();
        else saveDocument();
    } else if (index == 3) beginSaveAsDialog();
}
static void handlePathKey(SDL_Keycode key) {
    if (key == SDLK_ESCAPE) { gDialog = DIALOG_NONE; gPendingAction = ACTION_NONE; gStatus = "Cancelled"; }
    else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) acceptPathDialog();
    else if (key == SDLK_BACKSPACE && !gPathInput.empty()) gPathInput.erase(gPathInput.size() - 1);
}
static void handleEditorKey(const SDL_KeyboardEvent &key) {
    SDL_Keycode sym = key.keysym.sym;
    SDL_Keymod mod = (SDL_Keymod)key.keysym.mod;
    bool ctrl = (mod & KMOD_CTRL) != 0;
    bool shift = (mod & KMOD_SHIFT) != 0;

    if (ctrl) {
        if (sym == SDLK_n) { requestAction(ACTION_NEW); return; }
        if (sym == SDLK_o) { beginOpenDialog(); return; }
        if (sym == SDLK_s) { if (gCurrentPath.empty()) beginSaveAsDialog(); else saveDocument(); return; }
        if (sym == SDLK_a) { gSelectionAnchor = 0; gCursor = gDocument.size(); return; }
        if (sym == SDLK_c) {
            if (hasSelection()) { size_t a,b; selectionRange(&a,&b); gClipboard = gDocument.substr(a,b-a); gStatus = "Copied selection"; }
            return;
        }
        if (sym == SDLK_v) { insertText(gClipboard); return; }
    }

    switch (sym) {
        case SDLK_LEFT: moveCursor(previousCodepoint(gDocument, gCursor), shift); break;
        case SDLK_RIGHT: moveCursor(nextCodepoint(gDocument, gCursor), shift); break;
        case SDLK_UP: moveVertical(false, shift); break;
        case SDLK_DOWN: moveVertical(true, shift); break;
        case SDLK_HOME: moveCursor(lineStart(gCursor), shift); break;
        case SDLK_END: moveCursor(lineEnd(gCursor), shift); break;
        case SDLK_BACKSPACE: backspace(); break;
        case SDLK_DELETE: deleteForward(); break;
        case SDLK_RETURN: insertText("\n"); break;
        case SDLK_TAB: insertText("    "); break;
        case SDLK_ESCAPE: requestAction(ACTION_EXIT); break;
        default: break;
    }
}
static void handleEvent(const SDL_Event &event) {
    if (event.type == SDL_QUIT) { requestAction(ACTION_EXIT); return; }
    if (event.type == SDL_TEXTINPUT) {
        if (gDialog == DIALOG_OPEN || gDialog == DIALOG_SAVE) {
            if (gPathInput.size() + std::strlen(event.text.text) < 1024) gPathInput += event.text.text;
        } else if (gDialog == DIALOG_NONE) {
            insertText(event.text.text);
        }
        return;
    }
    if (event.type == SDL_KEYDOWN) {
        if (gDialog == DIALOG_OPEN || gDialog == DIALOG_SAVE) { handlePathKey(event.key.keysym.sym); return; }
        if (gDialog == DIALOG_CONFIRM) {
            SDL_Keycode k = event.key.keysym.sym;
            if (k == SDLK_LEFT) gDialogChoice = (gDialogChoice + 2) % 3;
            else if (k == SDLK_RIGHT) gDialogChoice = (gDialogChoice + 1) % 3;
            else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) confirmChoice();
            else if (k == SDLK_ESCAPE) { gDialog = DIALOG_NONE; gPendingAction = ACTION_NONE; }
            return;
        }
        handleEditorKey(event.key);
        return;
    }
    if (event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_LEFT && gDialog == DIALOG_NONE) {
        int x = event.button.x, y = event.button.y;
        if (y >= 88 && y <= 142 && x >= 48 && x < 48 + 4 * 176) {
            int index = (x - 48) / 176;
            gToolbarFocus = std::max(0, std::min(3, index));
            toolbarAction(gToolbarFocus);
        }
        return;
    }
}


static void logStage(const char *message);

static int loadKeyboardModule() {
    sceSysmoduleLoadModule(ORBIS_SYSMODULE_KEYBOARD);
    const char *sandbox = sceKernelGetFsSandboxRandomWord();
    char path[160], dir0[64], dir1[64];
    std::snprintf(dir0, sizeof(dir0), "/%s/common/lib/", sandbox ? sandbox : "system");
    std::snprintf(dir1, sizeof(dir1), "/%s/priv/lib/", sandbox ? sandbox : "system");
    const char *dirs[3] = { dir0, dir1, "/system/common/lib/" };
    int module = -1;
    for (int i = 0; i < 3 && module < 0; ++i) {
        std::snprintf(path, sizeof(path), "%slibSceKeyboard.sprx", dirs[i]);
        module = (int)sceKernelLoadStartModule(path, 0, NULL, 0, NULL, NULL);
    }
    if (module < 0) {
        sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_KEYBOARD);
        for (int i = 0; i < 3 && module < 0; ++i) {
            std::snprintf(path, sizeof(path), "%slibSceKeyboard.sprx", dirs[i]);
            module = (int)sceKernelLoadStartModule(path, 0, NULL, 0, NULL, NULL);
        }
    }
    if (module < 0) { logStage("KEYBOARD_MODULE_LOAD_FAILED"); return -1; }

    void *symbol = NULL;
    if (sceKernelDlsym(module, "sceKeyboardInit", &symbol) == 0) gKeyboardInit = (KeyboardInitFn)symbol;
    symbol = NULL;
    if (sceKernelDlsym(module, "sceKeyboardOpen", &symbol) == 0) gKeyboardOpen = (KeyboardOpenFn)symbol;
    symbol = NULL;
    if (sceKernelDlsym(module, "sceKeyboardReadState", &symbol) == 0) gKeyboardRead = (KeyboardReadFn)symbol;
    if (!gKeyboardInit || !gKeyboardOpen || !gKeyboardRead) {
        logStage("KEYBOARD_SYMBOLS_MISSING"); return -1;
    }
    int initResult = gKeyboardInit();
    int keyboardUser = -1;
    if (sceUserServiceGetInitialUser(&keyboardUser) != 0 || keyboardUser < 0) {
        logStage("KEYBOARD_USER_LOOKUP_FAILED"); return -1;
    }
    int handle = gKeyboardOpen(keyboardUser, 0, 0, NULL);
    if (initResult != 0) logStage("KEYBOARD_INIT_RETURNED_ERROR");
    return handle;
}

static SDL_Keymod keyboardModifiers(uint32_t mods) {
    SDL_Keymod result = KMOD_NONE;
    if (mods & (ORBIS_KEYBOARD_MOD_LEFT_CTRL | ORBIS_KEYBOARD_MOD_RIGHT_CTRL)) result = (SDL_Keymod)(result | KMOD_CTRL);
    if (mods & (ORBIS_KEYBOARD_MOD_LEFT_SHIFT | ORBIS_KEYBOARD_MOD_RIGHT_SHIFT)) result = (SDL_Keymod)(result | KMOD_SHIFT);
    if (mods & (ORBIS_KEYBOARD_MOD_LEFT_ALT | ORBIS_KEYBOARD_MOD_RIGHT_ALT)) result = (SDL_Keymod)(result | KMOD_ALT);
    return result;
}
static bool keyIsHeld(const uint16_t *keys, unsigned count, uint16_t key) {
    for (unsigned i = 0; i < count; ++i) if (keys[i] == key) return true;
    return false;
}
static void sendNativeKey(SDL_Keycode sym, SDL_Keymod mod) {
    SDL_KeyboardEvent key{};
    key.keysym.sym = sym;
    key.keysym.mod = mod;
    if (gDialog == DIALOG_OPEN || gDialog == DIALOG_SAVE) {
        if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER || sym == SDLK_ESCAPE || sym == SDLK_BACKSPACE) handlePathKey(sym);
    } else if (gDialog == DIALOG_CONFIRM) {
        if (sym == SDLK_LEFT) gDialogChoice = (gDialogChoice + 2) % 3;
        else if (sym == SDLK_RIGHT) gDialogChoice = (gDialogChoice + 1) % 3;
        else if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) confirmChoice();
        else if (sym == SDLK_ESCAPE) { gDialog = DIALOG_NONE; gPendingAction = ACTION_NONE; }
    } else handleEditorKey(key);
}
static void insertNativeCharacter(char ch) {
    if (gDialog == DIALOG_OPEN || gDialog == DIALOG_SAVE) {
        if (gPathInput.size() < 1023) gPathInput.push_back(ch);
    } else if (gDialog == DIALOG_NONE) insertText(std::string(1, ch));
}
static void processNativeUsage(uint16_t usage, uint32_t mods, uint32_t locks) {
    SDL_Keymod mod = keyboardModifiers(mods);
    bool shift = (mod & KMOD_SHIFT) != 0;
    bool caps = (locks & ORBIS_KEYBOARD_CAPS_LOCK) != 0;
    if (usage >= 0x04 && usage <= 0x1d) {
        char ch = (char)('a' + usage - 0x04);
        if (shift != caps) ch = (char)(ch - 'a' + 'A');
        if (mod & KMOD_CTRL) sendNativeKey((SDL_Keycode)(SDLK_a + usage - 0x04), mod);
        else insertNativeCharacter(ch);
        return;
    }
    if (usage >= 0x1e && usage <= 0x27) {
        static const char normal[] = "1234567890";
        static const char shifted[] = "!@#$%^&*()";
        insertNativeCharacter(shift ? shifted[usage - 0x1e] : normal[usage - 0x1e]);
        return;
    }
    switch (usage) {
        case 0x28: sendNativeKey(SDLK_RETURN, mod); return;
        case 0x29: sendNativeKey(SDLK_ESCAPE, mod); return;
        case 0x2a: sendNativeKey(SDLK_BACKSPACE, mod); return;
        case 0x2b: sendNativeKey(SDLK_TAB, mod); return;
        case 0x2c: insertNativeCharacter(' '); return;
        case 0x2d: insertNativeCharacter(shift ? '_' : '-'); return;
        case 0x2e: insertNativeCharacter(shift ? '+' : '='); return;
        case 0x2f: insertNativeCharacter(shift ? '{' : '['); return;
        case 0x30: insertNativeCharacter(shift ? '}' : ']'); return;
        case 0x31: insertNativeCharacter(shift ? '|' : '\\'); return;
        case 0x33: insertNativeCharacter(shift ? ':' : ';'); return;
        case 0x34: insertNativeCharacter(shift ? '"' : '\''); return;
        case 0x35: insertNativeCharacter(shift ? '~' : (char)0x60); return;
        case 0x36: insertNativeCharacter(shift ? '<' : ','); return;
        case 0x37: insertNativeCharacter(shift ? '>' : '.'); return;
        case 0x38: insertNativeCharacter(shift ? '?' : '/'); return;
        case 0x49: sendNativeKey(SDLK_INSERT, mod); return;
        case 0x4a: sendNativeKey(SDLK_HOME, mod); return;
        case 0x4b: sendNativeKey(SDLK_PAGEUP, mod); return;
        case 0x4c: sendNativeKey(SDLK_DELETE, mod); return;
        case 0x4d: sendNativeKey(SDLK_END, mod); return;
        case 0x4e: sendNativeKey(SDLK_PAGEDOWN, mod); return;
        case 0x4f: sendNativeKey(SDLK_RIGHT, mod); return;
        case 0x50: sendNativeKey(SDLK_LEFT, mod); return;
        case 0x51: sendNativeKey(SDLK_DOWN, mod); return;
        case 0x52: sendNativeKey(SDLK_UP, mod); return;
        default: return;
    }
}
static void pollNativeKeyboard() {
    if (gKeyboardHandle < 0 || !gKeyboardRead) return;
    OrbisKeyboardData data{};
    if (gKeyboardRead(gKeyboardHandle, &data) != 0) return;
    unsigned count = data.nkeys < 0 ? 0 : (unsigned)data.nkeys;
    if (count > 32) count = 32;
    for (unsigned i = 0; i < count; ++i) {
        uint16_t usage = data.keycodes[i];
        if (!keyIsHeld(gPreviousKeys, gPreviousKeyCount, usage))
            processNativeUsage(usage, data.mods, data.locks);
    }
    std::memcpy(gPreviousKeys, data.keycodes, count * sizeof(uint16_t));
    gPreviousKeyCount = count;
}

static void logStage(const char *message) {
    FILE *file = std::fopen("/data/PS4-Notepad.log", "a");
    if (file) { std::fprintf(file, "%s\n", message); std::fclose(file); }
}
static void stayAlive() { for (;;) SDL_Delay(1000); }

int main(int, char **) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir(DATA_DIR, 0777);
    FILE *oldLog = std::fopen("/data/PS4-Notepad.log", "w");
    if (oldLog) std::fclose(oldLog);
    logStage("ENTRY");

    // Match the known-working PS4 Calculator SDL2 startup sequence.
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        logStage(SDL_GetError());
        logStage("SDL_VIDEO_INIT_FAILED");
        return 1;
    }
    logStage("SDL_VIDEO_INIT_OK");

    // SDL-PS4 initializes the internal User Service in PS4_LoadModules().
    // Do not initialize it a second time here.
    int userId = -1;
    if (sceUserServiceGetInitialUser(&userId) != 0 || userId < 0) {
        logStage("GET_INITIAL_USER_FAILED");
        userId = -1;
    }
    if (scePadInit() != 0) logStage("PAD_INIT_FAILED");
    int padHandle = userId >= 0
        ? scePadOpen(userId, ORBIS_PAD_PORT_TYPE_STANDARD, 0, NULL) : -1;
    if (padHandle < 0) logStage("PAD_OPEN_FAILED");
    else logStage("NATIVE_PAD_OPEN_OK");

    // Match the known-working PS4 Calculator startup: its PS4 SDL backend
    // initializes Piglet during SDL_Init and creates the window without EGL flags.
    // SDL_WINDOW_OPENGL forces SDL_EGL_LoadLibrary(EGL_DEFAULT_DISPLAY), which
    // fails on this PS4 backend before PS4_CreateWindow() can create its surface.
    gWindow = SDL_CreateWindow("PS4 Notepad", SDL_WINDOWPOS_CENTERED,
                               SDL_WINDOWPOS_CENTERED, WINDOW_W, WINDOW_H,
                               SDL_WINDOW_SHOWN);
    if (!gWindow) {
        logStage(SDL_GetError());
        logStage("WINDOW_CREATE_FAILED");
        FT_Done_Face(gFont);
        FT_Done_FreeType(gFt);
        SDL_Quit();
        return 1;
    }
    logStage("WINDOW_CREATE_OK");

    // Use the same renderer selection as the confirmed-working PS4 Calculator.
    gRenderer = SDL_CreateRenderer(gWindow, -1,
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!gRenderer) {
        logStage(SDL_GetError());
        logStage("ACCELERATED_RENDERER_UNAVAILABLE");
        gRenderer = SDL_CreateRenderer(gWindow, -1, 0);
    }
    if (!gRenderer) {
        logStage(SDL_GetError());
        logStage("RENDERER_CREATE_FAILED");
        SDL_DestroyWindow(gWindow);
        FT_Done_Face(gFont);
        FT_Done_FreeType(gFt);
        SDL_Quit();
        return 1;
    }
    logStage("RENDERER_CREATE_OK");

    // Keep SDL-PS4's video/window initialization identical to the working
    // Calculator startup. Load FreeType only after the EGL window and renderer
    // exist; its module initialization must not run before PS4 window creation.
    if (sceSysmoduleLoadModule(ORBIS_SYSMODULE_FREETYPE_OL) < 0) {
        logStage("FREETYPE_MODULE_LOAD_FAILED");
        SDL_DestroyRenderer(gRenderer);
        SDL_DestroyWindow(gWindow);
        SDL_Quit();
        return 1;
    }
    if (FT_Init_FreeType(&gFt) != 0) {
        logStage("FREETYPE_INIT_FAILED");
        SDL_DestroyRenderer(gRenderer);
        SDL_DestroyWindow(gWindow);
        SDL_Quit();
        return 1;
    }
    if (FT_New_Face(gFt, FONT_PATH, 0, &gFont) != 0) {
        logStage("FONT_FILE_LOAD_FAILED");
        FT_Done_FreeType(gFt);
        SDL_DestroyRenderer(gRenderer);
        SDL_DestroyWindow(gWindow);
        SDL_Quit();
        return 1;
    }
    FT_Set_Char_Size(gFont, 0, 20 * 64, 72, 72);
    logStage("FREETYPE_READY");
    SDL_RenderSetLogicalSize(gRenderer, SCREEN_W, SCREEN_H);
    SDL_SetRenderDrawBlendMode(gRenderer, SDL_BLENDMODE_BLEND);
    SDL_StartTextInput();

    gStatus = "Ready - files are stored in /data/PS4-Notepad by default";
    gKeyboardHandle = loadKeyboardModule();
    logStage(gKeyboardHandle >= 0 ? "USB_KEYBOARD_OPEN_OK" : "USB_KEYBOARD_UNAVAILABLE");

    OrbisPadData padData{};
    uint32_t previousButtons = 0;

    bool firstFrameLogged = false;
    while (gRunning) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) handleEvent(event);
        pollNativeKeyboard();

        if (padHandle >= 0 && scePadReadState(padHandle, &padData) == 0) {
            const uint32_t buttons = padData.buttons;
            const uint32_t pressed = buttons & ~previousButtons;
            if (gDialog == DIALOG_CONFIRM) {
                if (pressed & ORBIS_PAD_BUTTON_LEFT) gDialogChoice = (gDialogChoice + 2) % 3;
                if (pressed & ORBIS_PAD_BUTTON_RIGHT) gDialogChoice = (gDialogChoice + 1) % 3;
                if (pressed & ORBIS_PAD_BUTTON_CROSS) confirmChoice();
                if (pressed & ORBIS_PAD_BUTTON_CIRCLE) {
                    gDialog = DIALOG_NONE; gPendingAction = ACTION_NONE;
                }
            } else if (gDialog == DIALOG_OPEN || gDialog == DIALOG_SAVE) {
                if (pressed & ORBIS_PAD_BUTTON_CROSS) acceptPathDialog();
                if (pressed & ORBIS_PAD_BUTTON_CIRCLE) {
                    gDialog = DIALOG_NONE; gPendingAction = ACTION_NONE;
                }
            } else {
                if (pressed & ORBIS_PAD_BUTTON_L1) gToolbarFocus = (gToolbarFocus + 3) % 4;
                if (pressed & ORBIS_PAD_BUTTON_R1) gToolbarFocus = (gToolbarFocus + 1) % 4;
                if (pressed & ORBIS_PAD_BUTTON_CROSS) toolbarAction(gToolbarFocus);
                if (pressed & ORBIS_PAD_BUTTON_OPTIONS) {
                    if (gCurrentPath.empty()) beginSaveAsDialog(); else saveDocument();
                }
                if (pressed & ORBIS_PAD_BUTTON_LEFT)
                    moveCursor(previousCodepoint(gDocument, gCursor), false);
                if (pressed & ORBIS_PAD_BUTTON_RIGHT)
                    moveCursor(nextCodepoint(gDocument, gCursor), false);
                if (pressed & ORBIS_PAD_BUTTON_UP) moveVertical(false, false);
                if (pressed & ORBIS_PAD_BUTTON_DOWN) moveVertical(true, false);
            }
            previousButtons = buttons;
        }

        renderFrame();
        if (!firstFrameLogged) {
            SDL_RendererInfo info{};
            if (SDL_GetRendererInfo(gRenderer, &info) == 0) {
                logStage(info.name ? info.name : "RENDERER_NAME_UNKNOWN");
            } else {
                logStage(SDL_GetError());
                logStage("RENDERER_INFO_FAILED");
            }
            logStage("FIRST_FRAME_PRESENT_CALLED");
            firstFrameLogged = true;
        }
    }

    logStage("UI_LOOP_EXITED");
    SDL_StopTextInput();
    if (padHandle >= 0) scePadClose(padHandle);
    clearGlyphCache();
    SDL_DestroyRenderer(gRenderer);
    SDL_DestroyWindow(gWindow);
    if (gFont) FT_Done_Face(gFont);
    if (gFt) FT_Done_FreeType(gFt);
    SDL_Quit();
    logStage("SDL_CLEANUP_DONE");
    return 0;
}
