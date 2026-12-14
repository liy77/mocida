#ifndef UIKIT_FONT_H
#define UIKIT_FONT_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#ifdef _WIN32
    #define SYSTEM_FONTS_PATH "C:\\Windows\\Fonts\\"
    // Prefer Segoe UI Variable (Win11) for clearer UI type; fall back to classic Segoe UI.
    static const char* find_default_windows_font(void) {
        static const char* candidates[] = {
            "C:\\Windows\\Fonts\\SegUIVar.ttf",
            "C:\\Windows\\Fonts\\SegoeUI-VF.ttf",
            "C:\\Windows\\Fonts\\segoeuivf.ttf",
            "C:\\Windows\\Fonts\\segoeui.ttf",
            NULL
        };
        for (int i = 0; candidates[i] != NULL; i++) {
            FILE* f = fopen(candidates[i], "r");
            if (f) {
                fclose(f);
                return candidates[i];
            }
        }
        return "C:\\Windows\\Fonts\\segoeui.ttf";
    }
    #define DEFAULT_FONT_PATH find_default_windows_font()

#elif defined(__APPLE__)
// Modern macOS keeps almost nothing in /Library/Fonts: system faces live
// in /System/Library/Fonts (+ its Supplemental/ subdir, where Arial.ttf
// actually is), and user fonts in ~/Library/Fonts. UISearchFonts walks all
// of those; this define is just the bootstrap root for the recursive walk.
#define SYSTEM_FONTS_PATH "/System/Library/Fonts/"

static const char* find_default_macos_font() {
    const char* candidates[] = {
        "/System/Library/Fonts/SFNS.ttf",               // San Francisco (system UI font)
        "/System/Library/Fonts/Helvetica.ttc",          // always present
        "/System/Library/Fonts/Supplemental/Arial.ttf", // family "Arial"
        "/Library/Fonts/Arial Unicode.ttf",
        NULL
    };
    for (int i = 0; candidates[i] != NULL; i++) {
        FILE* f = fopen(candidates[i], "r");
        if (f) {
            fclose(f);
            return candidates[i];
        }
    }
    return NULL;
}

#define DEFAULT_FONT_PATH find_default_macos_font()

#elif defined(__linux__)
#define SYSTEM_FONTS_PATH "/usr/share/fonts/"

static const char* find_default_linux_font() {
    const char* candidates[] = {
        "/usr/share/fonts/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
        NULL
    };

    for (int i = 0; candidates[i] != NULL; i++) {
        FILE* f = fopen(candidates[i], "r");
        if (f) {
            fclose(f);
            return candidates[i];
        }
    }

    return NULL; 
}

#define DEFAULT_FONT_PATH find_default_linux_font()
#endif


#include <stdlib.h>
#include <string.h>

/**
 * FontEntry structure representing a font entry.
 * It contains the font family name and the file path to the font.
 */
typedef struct FontEntry {
    char *family_name; /**< Family name reported by the font (e.g. "Arial"). */
    char *file_path;   /**< Absolute path to the .ttf / .otf file on disk. */
} FontEntry;

static FontEntry **UIFonts = NULL;

/**
 * Searches for available fonts in the system and populates the UIFonts map.
 * The map contains font family names as keys and their file paths as values.
 */
void UISearchFonts();

/**
 * CSS `@font-face`-style registration: bind `family` to a font file or URL.
 *
 * `src` may be:
 *   - a mocida:// key registered in app.bundle
 *   - an absolute / relative filesystem (or MEMFS) path to `.ttf` / `.otf` / `.ttc`
 *   - an `http://` / `https://` URL (downloaded into a cache file, then opened)
 *
 * When `family` is NULL/empty, the family name embedded in the font file is used.
 * Returns 1 on success, 0 on failure (see debug log / `UINet_Error` for URLs).
 */
int UIFont_Register(const char* family, const char* src);

/**
 * Like [`UIFont_Register`], but from already-loaded bytes (e.g. a bundled asset).
 * `ext` is a hint such as `".ttf"` / `".otf"` (default `.ttf`).
 */
int UIFont_RegisterData(const char* family, const void* data, size_t size, const char* ext);

/**
 * Resolve a family or comma-separated fallback list to a renderer key.
 * For a single family the key is a path. Pass stack keys unchanged to
 * widgets and measurement. Missing families are skipped, then the system
 * default is used. Copy the key before changing the font registry.
 */
char* UIGetFont(const char* family_name);

/**
 * Returns the path of the default font for widgets that don't set a family.
 * Desktop: a fixed system path. iOS: the first font bundled in the .app
 * (call UISearchFonts() first). May return NULL on iOS if no font shipped.
 * The returned string is borrowed — copy if you need to keep it.
 */
const char* UIGetDefaultFontPath(void);

/**
 * Destroys the UIFont object and frees allocated memory.
 * @param font The UIFont object to destroy.
 */
void UIFont_Destroy(FontEntry* font);

/**
 * Destroys the UIFonts map and frees allocated memory.
 * This function should be called when the application is closing or when fonts are no longer needed.
 */
void UIFonts_Destroy();

#endif // UIKIT_FONT_H
