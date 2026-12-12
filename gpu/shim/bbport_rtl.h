// SPDX-License-Identifier: GPL-2.0-or-later
// Right-to-left text (Arabic, Persian, Hebrew) for the overlay, which ImGui draws one glyph after the other,
// left to right: the chat showed Arabic as separate letters in reverse order (12/12, a player's picture,
// "كيف الحال" as "ك ي ف ا ل ح ا ل"). Arabic letters take their joined forms (the Presentation Forms the
// fonts carry, lam-alef as one glyph), the vowel marks go (ImGui cannot place them over a letter), and the
// right-to-left runs are put in display order: a simplified bidi, enough for chat lines.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace BbRtl {

inline std::vector<char32_t> Decode(std::string_view s) {
    std::vector<char32_t> out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!n || i + n > s.size()) {
            out.push_back(0xFFFD);
            ++i;
            continue;
        }
        char32_t cp = n == 1 ? c : n == 2 ? c & 0x1F : n == 3 ? c & 0x0F : c & 0x07;
        for (int k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        out.push_back(cp);
        i += n;
    }
    return out;
}

inline std::string Encode(const std::vector<char32_t>& cps) {
    std::string out;
    for (char32_t c : cps) {
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

inline bool IsRtl(char32_t c) {
    return (c >= 0x0590 && c <= 0x08FF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFF);
}

// Vowel marks and other combining Arabic signs: dropped, and no break in the joining.
inline bool IsMark(char32_t c) {
    return (c >= 0x064B && c <= 0x065F) || c == 0x0670 || (c >= 0x06D6 && c <= 0x06ED);
}

struct Forms {
    char32_t letter, isolated, final, initial, medial;  // initial/medial 0: joins only to the letter before
};

inline const Forms* FormsOf(char32_t c) {
    static const Forms table[] = {
        {0x0621, 0xFE80, 0, 0, 0},           {0x0622, 0xFE81, 0xFE82, 0, 0},
        {0x0623, 0xFE83, 0xFE84, 0, 0},      {0x0624, 0xFE85, 0xFE86, 0, 0},
        {0x0625, 0xFE87, 0xFE88, 0, 0},      {0x0626, 0xFE89, 0xFE8A, 0xFE8B, 0xFE8C},
        {0x0627, 0xFE8D, 0xFE8E, 0, 0},      {0x0628, 0xFE8F, 0xFE90, 0xFE91, 0xFE92},
        {0x0629, 0xFE93, 0xFE94, 0, 0},      {0x062A, 0xFE95, 0xFE96, 0xFE97, 0xFE98},
        {0x062B, 0xFE99, 0xFE9A, 0xFE9B, 0xFE9C}, {0x062C, 0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0},
        {0x062D, 0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4}, {0x062E, 0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8},
        {0x062F, 0xFEA9, 0xFEAA, 0, 0},      {0x0630, 0xFEAB, 0xFEAC, 0, 0},
        {0x0631, 0xFEAD, 0xFEAE, 0, 0},      {0x0632, 0xFEAF, 0xFEB0, 0, 0},
        {0x0633, 0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4}, {0x0634, 0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8},
        {0x0635, 0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC}, {0x0636, 0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0},
        {0x0637, 0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4}, {0x0638, 0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8},
        {0x0639, 0xFEC9, 0xFECA, 0xFECB, 0xFECC}, {0x063A, 0xFECD, 0xFECE, 0xFECF, 0xFED0},
        {0x0641, 0xFED1, 0xFED2, 0xFED3, 0xFED4}, {0x0642, 0xFED5, 0xFED6, 0xFED7, 0xFED8},
        {0x0643, 0xFED9, 0xFEDA, 0xFEDB, 0xFEDC}, {0x0644, 0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0},
        {0x0645, 0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4}, {0x0646, 0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8},
        {0x0647, 0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC}, {0x0648, 0xFEED, 0xFEEE, 0, 0},
        {0x0649, 0xFEEF, 0xFEF0, 0, 0},      {0x064A, 0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4},
        // Persian
        {0x067E, 0xFB56, 0xFB57, 0xFB58, 0xFB59}, {0x0686, 0xFB7A, 0xFB7B, 0xFB7C, 0xFB7D},
        {0x0698, 0xFB8A, 0xFB8B, 0, 0},      {0x06A9, 0xFB8E, 0xFB8F, 0xFB90, 0xFB91},
        {0x06AF, 0xFB92, 0xFB93, 0xFB94, 0xFB95}, {0x06CC, 0xFBFC, 0xFBFD, 0xFBFE, 0xFBFF},
    };
    for (const Forms& f : table)
        if (f.letter == c) return &f;
    return nullptr;
}

// Joins the letter after it (dual-joining letters and the tatweel).
inline bool JoinsNext(char32_t c) {
    if (c == 0x0640) return true;
    const Forms* f = FormsOf(c);
    return f && f->initial;
}

// Joins the letter before it.
inline bool JoinsPrevious(char32_t c) {
    if (c == 0x0640) return true;
    const Forms* f = FormsOf(c);
    return f && f->final;
}

inline char32_t LamAlef(char32_t alef, bool joined) {
    switch (alef) {
    case 0x0622: return joined ? 0xFEF6 : 0xFEF5;
    case 0x0623: return joined ? 0xFEF8 : 0xFEF7;
    case 0x0625: return joined ? 0xFEFA : 0xFEF9;
    case 0x0627: return joined ? 0xFEFC : 0xFEFB;
    default: return 0;
    }
}

/// Arabic letters in their joined forms, in logical order, without vowel marks.
inline std::vector<char32_t> Shape(const std::vector<char32_t>& in) {
    std::vector<char32_t> text;
    for (char32_t c : in)
        if (!IsMark(c)) text.push_back(c);
    std::vector<char32_t> out;
    for (size_t i = 0; i < text.size(); ++i) {
        const char32_t c = text[i];
        const Forms* f = FormsOf(c);
        if (!f) {
            out.push_back(c);
            continue;
        }
        const bool after = i > 0 && JoinsNext(text[i - 1]) && f->final;
        if (c == 0x0644 && i + 1 < text.size()) {
            if (const char32_t ligature = LamAlef(text[i + 1], after)) {
                out.push_back(ligature);
                ++i;
                continue;
            }
        }
        const bool before = f->initial && i + 1 < text.size() && JoinsPrevious(text[i + 1]);
        out.push_back(after && before ? f->medial : after ? f->final : before ? f->initial : f->isolated);
    }
    return out;
}

inline bool IsStrongLtr(char32_t c) {
    if (c < 0x80) return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    return !IsRtl(c) && c != 0x00A0 && !(c >= 0x2000 && c <= 0x206F) && !(c >= 0x3000 && c <= 0x303F && c != 0x3005);
}

inline bool IsDigit(char32_t c) { return (c >= '0' && c <= '9') || (c >= 0x0660 && c <= 0x0669) || (c >= 0x06F0 && c <= 0x06F9); }

inline char32_t Mirror(char32_t c) {
    switch (c) {
    case '(': return ')';
    case ')': return '(';
    case '[': return ']';
    case ']': return '[';
    case '{': return '}';
    case '}': return '{';
    case '<': return '>';
    case '>': return '<';
    default: return c;
    }
}

/// The text as it is drawn left to right: unchanged when it has no right-to-left letter.
inline std::vector<char32_t> Visual(const std::vector<char32_t>& logical) {
    bool any = false;
    for (char32_t c : logical) any = any || IsRtl(c);
    if (!any) return logical;
    const std::vector<char32_t> text = Shape(logical);
    const size_t n = text.size();
    // 1 right to left, 0 left to right, -1 not decided yet (spaces, punctuation)
    std::vector<int> dir(n, -1);
    int paragraph = -1;
    for (size_t i = 0; i < n; ++i) {
        if (IsDigit(text[i])) dir[i] = 0;          // numbers read left to right, Arabic-Indic ones too
        else if (IsRtl(text[i])) dir[i] = 1;
        else if (IsStrongLtr(text[i])) dir[i] = 0;
        if (paragraph < 0 && dir[i] >= 0 && !IsDigit(text[i])) paragraph = dir[i];
    }
    if (paragraph < 0) paragraph = 1;
    // a neutral between two letters of one direction takes it, otherwise the paragraph's
    for (size_t i = 0; i < n;) {
        if (dir[i] >= 0) {
            ++i;
            continue;
        }
        size_t j = i;
        while (j < n && dir[j] < 0) ++j;
        const int left = i > 0 ? dir[i - 1] : paragraph, right = j < n ? dir[j] : paragraph;
        const int d = left == right ? left : paragraph;
        for (size_t k = i; k < j; ++k) dir[k] = d;
        i = j;
    }
    struct Run {
        size_t begin, end;
        int dir;
    };
    std::vector<Run> runs;
    for (size_t i = 0; i < n;) {
        size_t j = i;
        while (j < n && dir[j] == dir[i]) ++j;
        runs.push_back({i, j, dir[i]});
        i = j;
    }
    if (paragraph == 1) {
        // the runs right to left; a left-to-right run keeps its own order
        std::vector<Run> reversed(runs.rbegin(), runs.rend());
        runs.swap(reversed);
    }
    std::vector<char32_t> out;
    out.reserve(n);
    for (const Run& r : runs) {
        if (r.dir == 1) {
            for (size_t k = r.end; k-- > r.begin;) out.push_back(Mirror(text[k]));
        } else {
            for (size_t k = r.begin; k < r.end; ++k) out.push_back(text[k]);
        }
    }
    return out;
}

inline bool HasRtl(std::string_view s) {
    for (char32_t c : Decode(s))
        if (IsRtl(c)) return true;
    return false;
}

inline std::string Visual(std::string_view s) { return Encode(Visual(Decode(s))); }

/// The text cut into lines no wider than width (measure: the drawn width of a visual string), each line in
/// display order; the first line has first_width. Words stay whole unless one alone is wider than a line.
template <typename Measure>
std::vector<std::string> WrapVisual(std::string_view s, float first_width, float width, Measure measure) {
    const std::vector<char32_t> text = Decode(s);
    std::vector<std::string> lines;
    std::vector<char32_t> line;
    size_t i = 0;
    float limit = first_width;
    while (i < text.size()) {
        size_t j = i;
        while (j < text.size() && text[j] != ' ') ++j;
        while (j < text.size() && text[j] == ' ') ++j;  // the word with its spaces
        std::vector<char32_t> candidate = line;
        candidate.insert(candidate.end(), text.begin() + i, text.begin() + j);
        std::vector<char32_t> trimmed = candidate;
        while (!trimmed.empty() && trimmed.back() == ' ') trimmed.pop_back();
        if (line.empty() || measure(Encode(Visual(trimmed))) <= limit) {
            line.swap(candidate);
            i = j;
            continue;
        }
        while (!line.empty() && line.back() == ' ') line.pop_back();
        lines.push_back(Encode(Visual(line)));
        line.clear();
        limit = width;
    }
    while (!line.empty() && line.back() == ' ') line.pop_back();
    if (!line.empty() || lines.empty()) lines.push_back(Encode(Visual(line)));
    return lines;
}

} // namespace BbRtl
