// PS4 Notepad - Phase 1 core editor
// Uses the OpenOrbis SDL2/FreeType integration as its PS4 platform foundation.
// Copyright (C) 2026 bubbleyt702
// SPDX-License-Identifier: GPL-3.0-or-later

#include <SDL2/SDL.h>
#include <orbis/Sysmodule.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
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

static void drawGlyph(unsigned int cp, int x, int baseline, Color color) {
    if (!gFont || FT_Load_Char(gFont, cp, FT_LOAD_RENDER) != 0) return;
    FT_GlyphSlot slot = gFont->glyph;
    FT_Bitmap &bm = slot->bitmap;
    int left = x + slot->bitmap_left;
    int top = baseline - slot->bitmap_top;
    setColor(color);
    for (unsigned int row = 0; row < bm.rows; ++row) {
        for (unsigned int col = 0; col < bm.width; ++col) {
            int pitch = bm.pitch;
            const unsigned char *line = pitch >= 0
                ? bm.buffer + row * (unsigned int)pitch
                : bm.buffer + (bm.rows - 1 - row) * (unsigned int)(-pitch);
            unsigned char coverage = line[col];
            if (coverage > 20) {
                SDL_SetRenderDrawColor(gRenderer, color.r, color.g, color.b, coverage);
                SDL_RenderDrawPoint(gRenderer, left + (int)col, top + (int)row);
            }
        }
    }
}
static int glyphAdvance(unsigned int cp) {
    if (!gFont || FT_Load_Char(gFont, cp, FT_LOAD_DEFAULT) != 0) return 12;
    return (int)(gFont->glyph->advance.x >> 6);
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

static void logStage(const char *message) {
    FILE *file = std::fopen("/data/PS4-Notepad.log", "a");
    if (file) { std::fprintf(file, "%s\n", message); std::fclose(file); }
}
static void stayAlive() { for (;;) SDL_Delay(1000); }

int main(int, char **) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir(DATA_DIR, 0777);
    logStage("ENTRY");

    // Match the known-working PS4 Calculator SDL2 startup sequence.
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        logStage("SDL_VIDEO_INIT_FAILED");
        stayAlive();
    }
    logStage("SDL_VIDEO_INIT_OK");

    OrbisUserServiceInitializeParams userParams{};
    userParams.priority = ORBIS_KERNEL_PRIO_FIFO_LOWEST;
    int userId = -1;
    if (sceUserServiceInitialize(&userParams) != 0) logStage("USER_SERVICE_INIT_FAILED");
    if (sceUserServiceGetInitialUser(&userId) != 0 || userId < 0) {
        logStage("GET_INITIAL_USER_FAILED");
        userId = -1;
    }
    if (scePadInit() != 0) logStage("PAD_INIT_FAILED");
    int padHandle = userId >= 0
        ? scePadOpen(userId, ORBIS_PAD_PORT_TYPE_STANDARD, 0, NULL) : -1;
    if (padHandle < 0) logStage("PAD_OPEN_FAILED");
    else logStage("NATIVE_PAD_OPEN_OK");

    if (sceSysmoduleLoadModule(ORBIS_SYSMODULE_FREETYPE_OL) < 0) {
        logStage("FREETYPE_MODULE_LOAD_FAILED");
        stayAlive();
    }
    if (FT_Init_FreeType(&gFt) != 0) {
        logStage("FREETYPE_INIT_FAILED");
        stayAlive();
    }
    if (FT_New_Face(gFt, FONT_PATH, 0, &gFont) != 0) {
        logStage("FONT_FILE_LOAD_FAILED");
        stayAlive();
    }
    FT_Set_Char_Size(gFont, 0, 20 * 64, 72, 72);
    logStage("FREETYPE_READY");

    gWindow = SDL_CreateWindow("PS4 Notepad", SDL_WINDOWPOS_CENTERED,
                               SDL_WINDOWPOS_CENTERED, WINDOW_W, WINDOW_H,
                               SDL_WINDOW_SHOWN);
    if (!gWindow) {
        logStage("WINDOW_CREATE_FAILED");
        stayAlive();
    }
    logStage("WINDOW_CREATE_OK");

    gRenderer = SDL_CreateRenderer(gWindow, -1,
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!gRenderer) gRenderer = SDL_CreateRenderer(gWindow, -1, 0);
    if (!gRenderer) {
        logStage("RENDERER_CREATE_FAILED");
        stayAlive();
    }
    logStage("RENDERER_CREATE_OK");
    SDL_RenderSetLogicalSize(gRenderer, SCREEN_W, SCREEN_H);
    SDL_SetRenderDrawBlendMode(gRenderer, SDL_BLENDMODE_BLEND);
    SDL_StartTextInput();

    gStatus = "Ready - files are stored in /data/PS4-Notepad by default";
    OrbisPadData padData{};
    uint32_t previousButtons = 0;

    while (gRunning) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) handleEvent(event);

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
        SDL_Delay(12);
    }

    logStage("UI_LOOP_EXITED");
    SDL_StopTextInput();
    if (padHandle >= 0) scePadClose(padHandle);
    SDL_DestroyRenderer(gRenderer);
    SDL_DestroyWindow(gWindow);
    if (gFont) FT_Done_Face(gFont);
    if (gFt) FT_Done_FreeType(gFt);
    SDL_Quit();
    logStage("SDL_CLEANUP_DONE");
    stayAlive();
    return 0;
}
