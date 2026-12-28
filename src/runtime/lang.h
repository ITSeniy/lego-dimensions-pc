// Fase 60: idioma do que o port mostra (tela de carregamento, janela de saves) e do idioma de sistema que o
// jogo recebe. Portugues se o Windows estiver em portugues; senao ingles nos textos do port e o idioma do
// Windows no jogo (quando o jogo o tem). `--lang pt|en` ou a variavel LD_LANG escolhem na mao.
#pragma once

#ifdef _WIN32
#include <windows.h>
#else
#include <cstdlib>
#include <strings.h>
#endif

#include <cstring>

namespace lang {

inline int StrICmp_(const char* a, const char* b) {
#ifdef _WIN32
    return _stricmp(a, b);
#else
    return strcasecmp(a, b);
#endif
}

inline int StrNICmp_(const char* a, const char* b, size_t n) {
#ifdef _WIN32
    return _strnicmp(a, b, n);
#else
    return strncasecmp(a, b, n);
#endif
}

// -1 = automatico (Windows / LD_LANG), 0 = ingles, 1 = portugues
inline int& Choice() {
    static int choice = -1;
    return choice;
}

#ifdef _WIN32
inline LANGID WindowsLanguage() {
    return GetUserDefaultUILanguage();
}
#endif

inline bool Pt() {
    if (Choice() >= 0) {
        return Choice() == 1;
    }
    static const bool pt = [] {
#ifdef _WIN32
        char value[8] = {};
        if (GetEnvironmentVariableA("LD_LANG", value, sizeof(value))) {
            return _strnicmp(value, "pt", 2) == 0;
        }
        return PRIMARYLANGID(WindowsLanguage()) == LANG_PORTUGUESE;
#else
        if (const char* v = std::getenv("LD_LANG")) {
            return StrNICmp_(v, "pt", 2) == 0;
        }
        if (const char* v = std::getenv("LC_ALL"); v && *v) {
            return StrNICmp_(v, "pt", 2) == 0;
        }
        if (const char* v = std::getenv("LANG"); v && *v) {
            return StrNICmp_(v, "pt", 2) == 0;
        }
        return false;
#endif
    }();
    return pt;
}

template <typename C>
const C* T(const C* pt, const C* en) {
    return Pt() ? pt : en;
}

// Fase 61: idioma do jogo escolhido a mao (codigo do PS4); -1 = segue Choice() / Windows
inline int& GameChoice() {
    static int code = -1;
    return code;
}

// `--lang pt|en|es|es-mx|fr|de|it|nl|da`: fora pt, os textos do port ficam em ingles.
inline void SetFromCode(const char* code) {
    if (!code || !*code) {
        Choice() = -1;
        return;
    }
    static const struct {
        const char* name;
        int ps4;
    } kExactCodes[] = {{"es-mx", 20}, {"es_mx", 20}, {"es-419", 20}, {"es-la", 20}, {"mex", 20}};
    for (const auto& entry : kExactCodes) {
        if (!StrICmp_(code, entry.name)) {
            Choice() = 0;
            GameChoice() = entry.ps4;
            return;
        }
    }
    static const struct {
        const char* name;
        int ps4;
    } kCodes[] = {{"en", 1}, {"fr", 2}, {"es", 3}, {"de", 4}, {"it", 5}, {"nl", 6}, {"da", 14}};
    if (!StrNICmp_(code, "pt", 2)) {
        Choice() = 1;
        return;
    }
    for (const auto& entry : kCodes) {
        if (!StrNICmp_(code, entry.name, 2)) {
            Choice() = 0;
            GameChoice() = entry.ps4;
            return;
        }
    }
    Choice() = -1;
}

// Codigo de idioma do sistema do PS4 (SCE_SYSTEM_PARAM_LANG_*) para o jogo.
inline int Ps4SystemLanguage() {
    if (GameChoice() >= 0) {
        return GameChoice();
    }
#ifdef _WIN32
    if (Choice() == 1 || (Choice() < 0 && Pt())) {
        return SUBLANGID(WindowsLanguage()) == SUBLANG_PORTUGUESE && PRIMARYLANGID(WindowsLanguage()) == LANG_PORTUGUESE ? 7 : 17;
    }
    if (Choice() == 0) {
        return 1;
    }
    const LANGID id = WindowsLanguage();
    switch (PRIMARYLANGID(id)) {
    case LANG_ENGLISH: return SUBLANGID(id) == SUBLANG_ENGLISH_UK ? 18 : 1;
    case LANG_FRENCH: return 2;
    case LANG_SPANISH: return SUBLANGID(id) == SUBLANG_SPANISH_MODERN || SUBLANGID(id) == SUBLANG_SPANISH ? 3 : 20;
    case LANG_GERMAN: return 4;
    case LANG_ITALIAN: return 5;
    case LANG_DUTCH: return 6;
    case LANG_DANISH: return 14;
    default: return 1;
    }
#else
    if (Choice() == 1 || (Choice() < 0 && Pt())) {
        return 17; // pt-BR
    }
    if (Choice() == 0) {
        return 1;
    }
    const char* loc = std::getenv("LC_ALL");
    if (!loc || !*loc) loc = std::getenv("LANG");
    if (loc) {
        if (!StrNICmp_(loc, "fr", 2)) return 2;
        if (!StrNICmp_(loc, "es_MX", 5) || !StrNICmp_(loc, "es_419", 6)) return 20;
        if (!StrNICmp_(loc, "es", 2)) return 3;
        if (!StrNICmp_(loc, "de", 2)) return 4;
        if (!StrNICmp_(loc, "it", 2)) return 5;
        if (!StrNICmp_(loc, "nl", 2)) return 6;
        if (!StrNICmp_(loc, "da", 2)) return 14;
        if (!StrNICmp_(loc, "en_GB", 5)) return 18;
    }
    return 1;
#endif
}

} // namespace lang
