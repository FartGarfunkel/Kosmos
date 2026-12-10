// text.h (parity1): text and language beyond the string tables of ui.h.
//
// Messages (ICU MessageFormat, the everyday part) in data/lang/<code>.json strings and ui::tr / Luau ui.tr / RML:
//   "{name} joined"                                         plain arguments (by name, or {0} {1} by position)
//   "{count, plural, =0 {no items} one {# item} other {# items}}"   plural forms by the language's CLDR rules
//   "{who, select, female {her ship} male {his ship} other {their ship}}"   gender / any choice
//   "{n, number}"                                           a number with the language's digit grouping
// Plural categories (zero one two few many other) for en de nl sv da no it es pt fr ja zh ko ar he ru uk pl cs tr
// and more (others use one/other). RML: [[key]] or [[key count=3 name=Ann]]; data bindings {{ 'key' | tr(n) }}.
//
// Translators: lang.export <code> <file.csv|file.po> writes key, English and the translation; lang.import <file>
// <code> [out.json] merges a filled CSV/PO back (default: the project's data/lang/<code>.json); lang.missing [code|all]
// lists keys without a translation, translations no English key has, and placeholders that differ.
//
// Scripts and fonts: the game UI's font engine is RmlUi's HarfBuzz engine (third_party/rmlui_harfbuzz) with
// SheenBidi runs: complex scripts are shaped (Arabic joining, Indic, ligatures) and right-to-left text is laid out
// right to left, also mixed with left-to-right words and numbers on one line. Glyphs a font lacks come from the
// fallback faces: assets/fonts/*Fallback* (bundled: a Japanese subset of Noto Sans JP — kana and the 2965 JIS level-1
// kanji — and Noto Sans Arabic, OFL) and then system fonts (Linux /usr/share/fonts, Windows Fonts: CJK, Arabic, Hebrew,
// Devanagari, Thai...; setting "ui.systemFonts": false skips them). A right-to-left UI language (ar he fa ur) gives
// every document lang + dir="rtl" (text direction; layouts are not mirrored: use text-align/flex-direction in RCSS).
//
// IME (Chinese, Japanese, Korean input): SDL's composition events go to the focused RmlUi text field, which shows the
// text being composed (underlined by RmlUi) until it is committed; the candidate window is placed at the caret.
// Test commands: ime.compose <text> [cursor], ime.commit <text>.
#pragma once
#include "core.h"

namespace Rml {
class FontEngineInterface;
class TextInputHandler;
}

namespace kosmos::text {
std::string format(const std::string& pattern, const json& args, const std::string& lang);
std::string pluralCategory(const std::string& lang, double n);   // "zero" "one" "two" "few" "many" "other"
bool isRtl(const std::string& lang);

// the string tables: engine data/lang + the project's, flattened ("opt.fov" -> "Field of view")
std::map<std::string, std::string> table(const std::string& code);
json missing(const std::string& code);                 // {missing: [...], unused: [...], placeholders: [...], counts}
bool exportTable(const std::string& code, const std::string& file, std::string& err);   // .csv or .po by extension
bool importTable(const std::string& file, const std::string& code, const std::string& outJson, int& count, std::string& err);

Rml::FontEngineInterface* fontEngine();               // before Rml::Initialise (ui.cpp)
int loadSystemFallbackFonts();                         // after the bundled faces; how many were loaded
void imeEdit(const std::string& text, int start, int length);   // one composition update (ui_input.cpp per SDL event)
void imeCaret(float x, float y, float lineHeight);
Rml::TextInputHandler* imeHandler();                   // Rml::SetTextInputHandler (ui.cpp)     // where the candidate window goes (RmlUi ActivateKeyboard)
void registerText();                                   // Engine::init: lang.*, ime.* commands
}  // namespace kosmos::text
