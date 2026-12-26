#pragma once
#include <SDL3_ttf/SDL_ttf.h>

// A cache entry owns both its primary face and SDL_ttf's borrowed fallbacks.
typedef struct {
    TTF_Font** items;
    size_t count;
} UIFontFallbacks;

TTF_Font* UIFont_OpenStack(const char* key, float size, UIFontFallbacks* fallbacks);
void UIFont_AppendFallback(TTF_Font* font, float size, const char* path, UIFontFallbacks* fallbacks);
void UIFont_CloseStack(TTF_Font* font, UIFontFallbacks* fallbacks);
