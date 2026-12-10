// text.cpp (parity1): messages with plurals/select (ICU MessageFormat subset), translation tables (CSV/PO export and
// import, missing-strings report), the HarfBuzz + SheenBidi font engine, system fallback fonts, IME. See text.h.
#include "text.h"

#include <FontEngineInterfaceHarfBuzz.h>   // third_party/rmlui_harfbuzz (RmlUi 6.3 sample, MIT)
#include <RmlUi/Core.h>
#include <RmlUi/Core/TextInputContext.h>
#include <RmlUi/Core/TextInputHandler.h>
#include <SDL.h>
#include <SheenBidi/SheenBidi.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <FontFaceHandleHarfBuzz.h>
#include <FontProvider.h>

#include <filesystem>
#include <map>
#include <set>
#include <sstream>

#include "app.h"
#include "ui.h"

namespace kosmos::text {

// ---- plural rules (CLDR, integers; fractions are "other" except where noted) ------------------------------------------------
std::string pluralCategory(const std::string& langIn, double n) {
  std::string lang = langIn.substr(0, langIn.find_first_of("-_"));
  bool integer = std::floor(n) == n;
  long long i = (long long)std::floor(std::abs(n));
  int m10 = (int)(i % 10), m100 = (int)(i % 100);
  static const std::set<std::string> none = {"ja", "zh", "ko", "th", "vi", "id", "ms", "lo", "my", "km"};
  static const std::set<std::string> zeroOne = {"fr", "pt", "hy", "kab", "ff"};   // 0 and 1 are "one"
  static const std::set<std::string> slavic = {"ru", "uk", "be", "sr", "hr", "bs"};
  if (none.count(lang)) return "other";
  if (zeroOne.count(lang)) return i < 2 ? "one" : "other";
  if (lang == "ar") {
    if (!integer) return "other";
    if (i == 0) return "zero";
    if (i == 1) return "one";
    if (i == 2) return "two";
    if (m100 >= 3 && m100 <= 10) return "few";
    if (m100 >= 11) return "many";
    return "other";
  }
  if (lang == "he") return !integer ? "other" : i == 1 ? "one" : i == 2 ? "two" : "other";
  if (slavic.count(lang)) {
    if (!integer) return "other";
    if (m10 == 1 && m100 != 11) return "one";
    if (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) return "few";
    return lang == "ru" || lang == "uk" || lang == "be" ? "many" : "other";
  }
  if (lang == "pl") {
    if (!integer) return "other";
    if (i == 1) return "one";
    if (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) return "few";
    return "many";
  }
  if (lang == "cs" || lang == "sk") return !integer ? "many" : i == 1 ? "one" : (i >= 2 && i <= 4) ? "few" : "other";
  return integer && i == 1 ? "one" : "other";   // en de nl sv da no it es el fi et hu tr bg ca ...
}
bool isRtl(const std::string& langIn) {
  std::string lang = langIn.substr(0, langIn.find_first_of("-_"));
  return lang == "ar" || lang == "he" || lang == "fa" || lang == "ur" || lang == "ps" || lang == "yi" || lang == "dv" || lang == "ug";
}

// ---- messages -------------------------------------------------------------------------------------------------------------
namespace {
std::string numberText(double v, const std::string& langIn, bool group) {
  std::string lang = langIn.substr(0, langIn.find_first_of("-_"));
  bool commaDecimal = lang == "de" || lang == "fr" || lang == "es" || lang == "it" || lang == "pt" || lang == "ru" || lang == "pl" ||
                      lang == "nl" || lang == "sv" || lang == "da" || lang == "cs" || lang == "tr" || lang == "uk";
  std::string sep = !group ? "" : lang == "fr" || lang == "sv" || lang == "ru" || lang == "pl" || lang == "cs" || lang == "uk" ? "\u202f" : commaDecimal ? "." : ",";
  bool integer = std::floor(v) == v && std::abs(v) < 1e15;
  std::string s = integer ? strf("%lld", (long long)v) : strf("%.2f", v);
  if (!integer)
    while (!s.empty() && s.back() == '0') s.pop_back();
  size_t dot = s.find('.');
  std::string ip = s.substr(0, dot), fp = dot == std::string::npos ? "" : s.substr(dot + 1);
  bool neg = !ip.empty() && ip[0] == '-';
  if (neg) ip.erase(0, 1);
  if (!sep.empty() && ip.size() > 3 && !(lang == "es" && ip.size() == 4))   // (Spanish groups from 5 digits)
    for (int k = (int)ip.size() - 3; k > 0; k -= 3) ip.insert((size_t)k, sep);
  return (neg ? "-" : "") + ip + (fp.empty() ? "" : (commaDecimal ? "," : ".") + fp);
}
std::string trim(std::string s) {
  s.erase(0, s.find_first_not_of(" \t\n\r"));
  s.erase(s.find_last_not_of(" \t\n\r") + 1);
  return s;
}
// the matching close brace of the '{' at i (nesting); npos if none
size_t closeOf(const std::string& s, size_t i) {
  int depth = 0;
  for (size_t k = i; k < s.size(); k++) {
    if (s[k] == '{') depth++;
    else if (s[k] == '}' && --depth == 0) return k;
  }
  return std::string::npos;
}
bool argOf(const json& args, const std::string& name, json& out) {
  if (args.is_object()) {
    auto it = args.find(name);
    if (it == args.end()) return false;
    out = *it;
    return true;
  }
  if (args.is_array() && !name.empty() && std::all_of(name.begin(), name.end(), ::isdigit)) {
    size_t i = std::stoul(name);
    if (i >= args.size()) return false;
    out = args[i];
    return true;
  }
  return false;
}
bool numberOf(const json& v, double& out) {
  if (v.is_number()) return out = v.get<double>(), true;
  if (v.is_string()) {
    const std::string& s = v.get_ref<const std::string&>();
    char* end = nullptr;
    out = strtod(s.c_str(), &end);
    return end != s.c_str() && *end == 0;
  }
  return false;
}
std::string valueText(const json& v) { return v.is_string() ? v.get<std::string>() : v.is_null() ? "" : v.dump(); }

std::string formatImpl(const std::string& p, const json& args, const std::string& lang, int depth);
// "selector {message} selector {message} ..." -> pairs
std::vector<std::pair<std::string, std::string>> options(const std::string& body, double* offset) {
  std::vector<std::pair<std::string, std::string>> r;
  size_t i = 0;
  while (i < body.size()) {
    size_t b = body.find('{', i);
    if (b == std::string::npos) break;
    std::string sel = trim(body.substr(i, b - i));
    if (sel.rfind("offset:", 0) == 0) {   // "offset:1 =0 {...}"
      size_t sp = sel.find_first_of(" \t");
      if (offset) *offset = std::atof(sel.substr(7, sp == std::string::npos ? std::string::npos : sp - 7).c_str());
      sel = sp == std::string::npos ? "" : trim(sel.substr(sp));
    }
    size_t e = closeOf(body, b);
    if (e == std::string::npos) break;
    r.push_back({sel, body.substr(b + 1, e - b - 1)});
    i = e + 1;
  }
  return r;
}
// '#' at the message's own level (not inside nested arguments) -> the number
std::string hashToNumber(const std::string& m, const std::string& num) {
  std::string r;
  int depth = 0;
  for (char c : m) {
    if (c == '{') depth++;
    if (c == '}') depth--;
    if (c == '#' && depth == 0) r += num;
    else r += c;
  }
  return r;
}
std::string argument(const std::string& inner, const json& args, const std::string& lang, int depth) {
  size_t c1 = inner.find(',');
  std::string name = trim(inner.substr(0, c1));
  json v;
  bool have = argOf(args, name, v);
  if (c1 == std::string::npos) return have ? valueText(v) : "{" + inner + "}";
  size_t c2 = inner.find(',', c1 + 1);
  std::string kind = trim(inner.substr(c1 + 1, c2 == std::string::npos ? std::string::npos : c2 - c1 - 1));
  std::string body = c2 == std::string::npos ? "" : inner.substr(c2 + 1);
  if (kind == "number") {
    double n = 0;
    return have && numberOf(v, n) ? numberText(n, lang, true) : have ? valueText(v) : "{" + inner + "}";
  }
  if (kind == "plural" || kind == "selectordinal") {
    double n = 0, offset = 0;
    if (!have || !numberOf(v, n)) n = 0;
    auto opts = options(body, &offset);
    std::string exact = "=" + numberText(n, "en", false);
    std::string cat = kind == "plural" ? pluralCategory(lang, n - offset) : "other";
    const std::string* pick = nullptr;
    for (auto& [sel, msg] : opts)
      if (sel == exact) pick = &msg;
    if (!pick)
      for (auto& [sel, msg] : opts)
        if (sel == cat) pick = &msg;
    if (!pick)
      for (auto& [sel, msg] : opts)
        if (sel == "other") pick = &msg;
    if (!pick) return "";
    return formatImpl(hashToNumber(*pick, numberText(n - offset, lang, true)), args, lang, depth + 1);
  }
  if (kind == "select") {
    std::string key = have ? valueText(v) : "";
    auto opts = options(body, nullptr);
    for (auto& [sel, msg] : opts)
      if (sel == key) return formatImpl(msg, args, lang, depth + 1);
    for (auto& [sel, msg] : opts)
      if (sel == "other") return formatImpl(msg, args, lang, depth + 1);
    return "";
  }
  return have ? valueText(v) : "{" + inner + "}";
}
std::string formatImpl(const std::string& p, const json& args, const std::string& lang, int depth) {
  if (depth > 8 || p.find('{') == std::string::npos) return p;
  std::string out;
  size_t i = 0;
  while (i < p.size()) {
    if (p[i] == '\'' && i + 1 < p.size() && p[i + 1] == '\'') {   // '' -> '
      out += '\'';
      i += 2;
      continue;
    }
    if (p[i] == '\'' && i + 1 < p.size() && (p[i + 1] == '{' || p[i + 1] == '}')) {   // '{literal}'
      size_t e = p.find('\'', i + 1);
      if (e != std::string::npos) {
        out += p.substr(i + 1, e - i - 1);
        i = e + 1;
        continue;
      }
    }
    if (p[i] == '{') {
      size_t e = closeOf(p, i);
      if (e == std::string::npos) {
        out += p.substr(i);
        break;
      }
      out += argument(p.substr(i + 1, e - i - 1), args, lang, depth);
      i = e + 1;
      continue;
    }
    out += p[i++];
  }
  return out;
}
}  // namespace

std::string format(const std::string& pattern, const json& args, const std::string& lang) { return formatImpl(pattern, args, lang, 0); }

// ---- string tables ---------------------------------------------------------------------------------------------------------
namespace {
void flatten(const json& j, const std::string& prefix, std::map<std::string, std::string>& out) {
  if (!j.is_object()) return;
  for (auto& [k, v] : j.items()) {
    std::string key = prefix.empty() ? k : prefix + "." + k;
    if (v.is_object()) flatten(v, key, out);
    else out[key] = v.is_string() ? v.get<std::string>() : v.dump();
  }
}
std::vector<std::string> langFiles(const std::string& code) {
  std::vector<std::string> f = {paths::data("lang/" + code + ".json")};
  if (!paths::project().empty()) f.push_back(paths::projectFile("data/lang/" + code + ".json"));
  return f;
}
// the argument names a message uses ({name}, {count, plural, ...}), sorted
std::set<std::string> argNames(const std::string& m) {
  std::set<std::string> r;
  for (size_t i = 0; i < m.size(); i++) {
    if (m[i] != '{' || (i > 0 && m[i - 1] == '\'')) continue;
    size_t e = m.find_first_of(",}", i + 1);
    if (e == std::string::npos) break;
    std::string n = trim(m.substr(i + 1, e - i - 1));
    bool ident = !n.empty() && std::all_of(n.begin(), n.end(), [](char c) { return isalnum((unsigned char)c) || c == '_'; });
    if (ident) r.insert(n);
  }
  return r;
}
std::string csvField(const std::string& s) {
  if (s.find_first_of(",\"\n\r") == std::string::npos) return s;
  std::string r = "\"";
  for (char c : s) r += c == '"' ? std::string("\"\"") : std::string(1, c);
  return r + "\"";
}
std::string poString(const std::string& s) {
  std::string r = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') r += '\\', r += c;
    else if (c == '\n') r += "\\n";
    else if (c == '\t') r += "\\t";
    else r += c;
  }
  return r + "\"";
}
std::vector<std::vector<std::string>> parseCsv(const std::string& t) {
  std::vector<std::vector<std::string>> rows(1);
  std::string f;
  bool q = false, any = false;
  for (size_t i = 0; i < t.size(); i++) {
    char c = t[i];
    if (q) {
      if (c == '"' && i + 1 < t.size() && t[i + 1] == '"') f += '"', i++;
      else if (c == '"') q = false;
      else f += c;
      continue;
    }
    if (c == '"') q = true, any = true;
    else if (c == ',') rows.back().push_back(f), f.clear(), any = false;
    else if (c == '\n' || c == '\r') {
      if (c == '\r' && i + 1 < t.size() && t[i + 1] == '\n') i++;
      rows.back().push_back(f), f.clear(), any = false;
      rows.emplace_back();
    } else f += c, any = true;
  }
  if (any || !f.empty() || !rows.back().empty()) rows.back().push_back(f);
  std::erase_if(rows, [](auto& r) { return r.empty() || (r.size() == 1 && r[0].empty()); });
  return rows;
}
std::string poUnquote(const std::string& line) {
  size_t a = line.find('"'), b = line.rfind('"');
  if (a == std::string::npos || b <= a) return "";
  std::string r;
  for (size_t i = a + 1; i < b; i++) {
    if (line[i] == '\\' && i + 1 < b) {
      char n = line[++i];
      r += n == 'n' ? '\n' : n == 't' ? '\t' : n;
    } else r += line[i];
  }
  return r;
}
// key -> translation from a .po file (msgctxt = key; without one, msgid is the key)
std::map<std::string, std::string> parsePo(const std::string& t) {
  std::map<std::string, std::string> r;
  std::string ctx, id, str, *cur = nullptr;
  auto flush = [&] {
    std::string key = ctx.empty() ? id : ctx;
    if (!key.empty() && !str.empty()) r[key] = str;
    ctx.clear(), id.clear(), str.clear(), cur = nullptr;
  };
  std::istringstream in(t);
  for (std::string line; std::getline(in, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::string l = trim(line);
    if (l.empty()) {
      flush();
      continue;
    }
    if (l[0] == '#') continue;
    if (l.rfind("msgctxt", 0) == 0) {
      if (!str.empty() || !id.empty()) flush();
      ctx = poUnquote(l), cur = &ctx;
    } else if (l.rfind("msgid", 0) == 0) {
      if (!str.empty()) flush();
      id = poUnquote(l), cur = &id;
    } else if (l.rfind("msgstr", 0) == 0) str = poUnquote(l), cur = &str;
    else if (l[0] == '"' && cur) *cur += poUnquote(l);
  }
  flush();
  return r;
}
}  // namespace

std::map<std::string, std::string> table(const std::string& code) {
  std::map<std::string, std::string> r;
  for (auto& f : langFiles(code)) {
    json j;
    if (fileExists(f) && loadJson(f, j)) flatten(j, "", r);
  }
  return r;
}

json missing(const std::string& code) {
  auto en = table("en"), tr = table(code);
  json miss = json::array(), unused = json::array(), ph = json::array();
  for (auto& [k, v] : en) {
    if (k.rfind("_", 0) == 0) continue;
    auto it = tr.find(k);
    if (it == tr.end()) miss.push_back(k);
    else if (argNames(v) != argNames(it->second)) ph.push_back({{"key", k}, {"en", v}, {code, it->second}});
  }
  for (auto& [k, v] : tr)
    if (k.rfind("_", 0) != 0 && !en.count(k)) unused.push_back(k);
  size_t total = 0;
  for (auto& [k, v] : en) total += k.rfind("_", 0) != 0;
  return {{"language", code}, {"strings", total}, {"translated", total - miss.size()}, {"missing", miss}, {"unused", unused}, {"placeholders", ph}};
}

bool exportTable(const std::string& code, const std::string& file, std::string& err) {
  auto en = table("en"), tr = table(code);
  bool po = file.size() > 3 && file.substr(file.size() - 3) == ".po";
  std::string out;
  if (po) {
    out = "# Kosmos UI strings: English -> " + code + ". msgctxt is the key; fill msgstr. Keep {placeholders} and\n"
          "# {count, plural, one {...} other {...}} forms (the forms this language needs: zero one two few many other).\n"
          "msgid \"\"\nmsgstr \"\"\n\"Language: " + code + "\\n\"\n\"Content-Type: text/plain; charset=UTF-8\\n\"\n\n";
    for (auto& [k, v] : en) {
      if (k.rfind("_", 0) == 0) continue;
      auto it = tr.find(k);
      out += "msgctxt " + poString(k) + "\nmsgid " + poString(v) + "\nmsgstr " + poString(it == tr.end() ? "" : it->second) + "\n\n";
    }
  } else {
    out = "key,en," + code + "\n";
    for (auto& [k, v] : en) {
      if (k.rfind("_", 0) == 0) continue;
      auto it = tr.find(k);
      out += csvField(k) + "," + csvField(v) + "," + csvField(it == tr.end() ? "" : it->second) + "\n";
    }
  }
  if (!writeFile(file, out)) return err = "cannot write " + file, false;
  return true;
}

bool importTable(const std::string& file, const std::string& code, const std::string& outJson, int& count, std::string& err) {
  std::string t;
  if (!readFile(file, t)) return err = "cannot read " + file, false;
  if (t.rfind("\xEF\xBB\xBF", 0) == 0) t.erase(0, 3);   // (spreadsheets write a BOM)
  std::map<std::string, std::string> kv;
  bool po = file.size() > 3 && file.substr(file.size() - 3) == ".po";
  if (po) kv = parsePo(t);
  else {
    auto rows = parseCsv(t);
    if (rows.empty()) return err = "empty file", false;
    int col = -1;   // the column named for the language, else the last one
    for (size_t c = 0; c < rows[0].size(); c++)
      if (trim(rows[0][c]) == code) col = (int)c;
    if (col < 0) col = (int)rows[0].size() - 1;
    if (col < 1) return err = "no translation column", false;
    for (size_t r = 1; r < rows.size(); r++)
      if ((int)rows[r].size() > col && !rows[r][0].empty() && !rows[r][col].empty()) kv[trim(rows[r][0])] = rows[r][col];
  }
  std::string dest = !outJson.empty() ? outJson : paths::project().empty() ? paths::data("lang/" + code + ".json") : paths::projectFile("data/lang/" + code + ".json");
  json j = json::object();
  if (fileExists(dest) && !loadJson(dest, j)) return err = "cannot parse " + dest, false;
  if (!j.contains("_name")) j["_name"] = code;
  count = 0;
  for (auto& [k, v] : kv) {   // "a.b.c" -> {"a": {"b": {"c": v}}}
    json* node = &j;
    size_t a = 0;
    for (size_t b; (b = k.find('.', a)) != std::string::npos; a = b + 1) {
      json& next = (*node)[k.substr(a, b - a)];
      if (!next.is_object()) next = json::object();
      node = &next;
    }
    (*node)[k.substr(a)] = v;
    count++;
  }
  if (!saveJson(dest, j)) return err = "cannot write " + dest, false;
  return true;
}

// ---- the font engine: HarfBuzz shaping, lines split into bidi runs (SheenBidi) --------------------------------------------
namespace {
struct Run {
  size_t offset = 0, length = 0;
  bool rtl = false;
};
bool hasRtl(Rml::StringView s) {
  for (const char* p = s.begin(); p < s.end();) {
    unsigned char c = (unsigned char)*p;
    char32_t cp;
    int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
    if (p + n > s.end()) break;
    cp = n == 1 ? c : n == 2 ? (c & 0x1f) : n == 3 ? (c & 0x0f) : (c & 0x07);
    for (int k = 1; k < n; k++) cp = (cp << 6) | ((unsigned char)p[k] & 0x3f);
    p += n;
    if ((cp >= 0x0590 && cp <= 0x08FF) || (cp >= 0xFB1D && cp <= 0xFDFF) || (cp >= 0xFE70 && cp <= 0xFEFF) || (cp >= 0x10800 && cp <= 0x10FFF) ||
        (cp >= 0x1E800 && cp <= 0x1EFFF))
      return true;
  }
  return false;
}
// visual-order runs; false: one plain left-to-right run (nothing to do)
bool bidiRuns(Rml::StringView s, Rml::Style::Direction dir, std::vector<Run>& out) {
  if (s.size() == 0 || (dir != Rml::Style::Direction::Rtl && !hasRtl(s))) return false;
  SBCodepointSequence seq{SBStringEncodingUTF8, (void*)s.begin(), (SBUInteger)s.size()};
  SBAlgorithmRef algo = SBAlgorithmCreate(&seq);
  if (!algo) return false;
  SBLevel base = dir == Rml::Style::Direction::Rtl ? 1 : dir == Rml::Style::Direction::Ltr ? 0 : SBLevelDefaultLTR;
  SBParagraphRef para = SBAlgorithmCreateParagraph(algo, 0, (SBUInteger)s.size(), base);
  if (!para) {
    SBAlgorithmRelease(algo);
    return false;
  }
  SBUInteger len = SBParagraphGetLength(para);
  SBLineRef line = SBParagraphCreateLine(para, 0, len);
  if (line) {
    const SBRun* runs = SBLineGetRunsPtr(line);
    for (SBUInteger i = 0, n = SBLineGetRunCount(line); i < n; i++) out.push_back({(size_t)runs[i].offset, (size_t)runs[i].length, (runs[i].level & 1) != 0});
    SBLineRelease(line);
  }
  SBParagraphRelease(para);
  SBAlgorithmRelease(algo);
  if (len < s.size()) out.push_back({(size_t)len, s.size() - (size_t)len, false});
  return !out.empty();
}

// Pieces of a line, in visual order, each shaped whole by one face. A face run keeps going while its face has the
// characters (spaces and punctuation stay inside an Arabic or Japanese run); a character the document's own face lacks
// goes to the first fallback face that has it. Shaping a whole run with the fallback face (instead of patching single
// glyphs, as the sample's fallback does) keeps Arabic letters joined and runs in their order.
struct Piece {
  size_t offset = 0, length = 0;
  bool rtl = false;
  FontFaceHandleHarfBuzz* face = nullptr;   // null: the document's face
};
char32_t nextCp(const char*& p, const char* end) {
  unsigned char c = (unsigned char)*p;
  int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
  if (p + n > end) n = (int)(end - p);
  char32_t cp = n == 1 ? c : n == 2 ? (c & 0x1f) : n == 3 ? (c & 0x0f) : (c & 0x07);
  for (int k = 1; k < n; k++) cp = (cp << 6) | ((unsigned char)p[k] & 0x3f);
  p += std::max(n, 1);
  return cp;
}
bool covers(FontFaceHandleHarfBuzz* f, char32_t cp) {
  return f && f->GetFreeTypeFace() && FT_Get_Char_Index((FT_Face)f->GetFreeTypeFace(), (FT_ULong)cp) != 0;
}
bool neutral(char32_t cp) { return cp < 0x80 ? !isalpha((int)cp) : (cp >= 0x2000 && cp <= 0x206F) || (cp >= 0x3000 && cp <= 0x3003); }
void facePieces(FontFaceHandleHarfBuzz* doc, Rml::StringView s, const Run& run, std::vector<Piece>& out) {
  std::vector<Piece> ps;
  const char* base = s.begin();
  const char* p = base + run.offset;
  const char* end = p + run.length;
  int size = doc->GetFontMetrics().size;
  FontFaceHandleHarfBuzz* cur = nullptr;
  bool started = false;
  while (p < end) {
    const char* at = p;
    char32_t cp = nextCp(p, end);
    FontFaceHandleHarfBuzz* want = cur;
    FontFaceHandleHarfBuzz* curFace = cur ? cur : doc;
    if (!started || !(covers(curFace, cp) && (cur == nullptr || neutral(cp) || !covers(doc, cp)))) {
      if (covers(doc, cp) || cp < 0x20) want = nullptr;
      else {
        want = nullptr;
        for (int i = 0, n = FontProvider::CountFallbackFontFaces(); i < n; i++)
          if (FontFaceHandleHarfBuzz* f = FontProvider::GetFallbackFontFace(i, size); f && f != doc && covers(f, cp)) {
            want = f;
            break;
          }
      }
    }
    if (!started || want != cur) {
      ps.push_back({(size_t)(at - base), 0, run.rtl, want});
      cur = want;
      started = true;
    }
    ps.back().length = (size_t)(p - base) - ps.back().offset;
  }
  if (run.rtl) std::reverse(ps.begin(), ps.end());   // right-to-left: the logical pieces right to left
  out.insert(out.end(), ps.begin(), ps.end());
}
bool pieces(Rml::FontFaceHandle h, Rml::StringView s, Rml::Style::Direction dir, std::vector<Piece>& out) {
  auto* doc = reinterpret_cast<FontFaceHandleHarfBuzz*>(h);
  if (!doc || s.size() == 0) return false;
  std::vector<Run> runs;
  if (!bidiRuns(s, dir, runs)) {   // left to right; any character the face lacks?
    bool all = true;
    for (const char* p = s.begin(); p < s.end();) {
      char32_t cp = nextCp(p, s.end());
      if (cp >= 0x20 && !covers(doc, cp)) {
        all = false;
        break;
      }
    }
    if (all) return false;
    runs.push_back({0, s.size(), false});
  }
  for (auto& r : runs) facePieces(doc, s, r, out);
  return true;
}

class KosmosFontEngine final : public FontEngineInterfaceHarfBuzz {
 public:
  // text drawn with a fallback face uses that face's glyph textures: its changes must regenerate the text too
  int GetVersion(Rml::FontFaceHandle h) override {
    int v = FontEngineInterfaceHarfBuzz::GetVersion(h);
    auto* doc = reinterpret_cast<FontFaceHandleHarfBuzz*>(h);
    if (!doc) return v;
    int size = doc->GetFontMetrics().size;
    for (int i = 0, n = FontProvider::CountFallbackFontFaces(); i < n; i++)
      if (FontFaceHandleHarfBuzz* f = FontProvider::GetFallbackFontFace(i, size); f && f != doc) v = v * 31 + f->GetVersion();
    return v;
  }
  int GetStringWidth(Rml::FontFaceHandle h, Rml::StringView s, const Rml::TextShapingContext& c, Rml::Character prior) override {
    std::vector<Piece> ps;
    if (!pieces(h, s, c.text_direction, ps)) return FontEngineInterfaceHarfBuzz::GetStringWidth(h, s, c, prior);
    int w = 0;
    for (auto& r : ps) {
      Rml::TextShapingContext rc{c.language, r.rtl ? Rml::Style::Direction::Rtl : Rml::Style::Direction::Ltr, c.font_kerning, c.letter_spacing};
      Rml::FontFaceHandle fh = r.face ? reinterpret_cast<Rml::FontFaceHandle>(r.face) : h;
      w += FontEngineInterfaceHarfBuzz::GetStringWidth(fh, Rml::StringView(s.begin() + r.offset, s.begin() + r.offset + r.length), rc, Rml::Character::Null);
    }
    return w;
  }
  int GenerateString(Rml::RenderManager& rm, Rml::FontFaceHandle h, Rml::FontEffectsHandle fx, Rml::StringView s, Rml::Vector2f pos,
                     Rml::ColourbPremultiplied colour, float opacity, const Rml::TextShapingContext& c, Rml::TexturedMeshList& meshes) override {
    std::vector<Piece> ps;
    if (!pieces(h, s, c.text_direction, ps)) return FontEngineInterfaceHarfBuzz::GenerateString(rm, h, fx, s, pos, colour, opacity, c, meshes);
    int w = 0;
    for (auto& r : ps) {
      Rml::TextShapingContext rc{c.language, r.rtl ? Rml::Style::Direction::Rtl : Rml::Style::Direction::Ltr, c.font_kerning, c.letter_spacing};
      // a fallback face draws its run without the document's font effects (their layers belong to the document's face)
      Rml::FontFaceHandle fh = r.face ? reinterpret_cast<Rml::FontFaceHandle>(r.face) : h;
      // (the sample's GenerateString fills its list from the start: each piece gets its own, appended afterwards)
      Rml::TexturedMeshList part;
      w += FontEngineInterfaceHarfBuzz::GenerateString(rm, fh, r.face ? Rml::FontEffectsHandle(0) : fx,
                                                       Rml::StringView(s.begin() + r.offset, s.begin() + r.offset + r.length),
                                                       pos + Rml::Vector2f((float)w, 0), colour, opacity, rc, part);
      for (auto& m : part) meshes.push_back(std::move(m));
    }
    return w;
  }
};
}  // namespace

Rml::FontEngineInterface* fontEngine() {
  static KosmosFontEngine* e = new KosmosFontEngine();   // outlives Rml::Shutdown
  return e;
}

// system fonts that fill in scripts the bundled faces lack (one face per entry: the first file found)
int loadSystemFallbackFonts() {
  if (!settings().value("ui.systemFonts", true)) return 0;
  namespace fs = std::filesystem;
  // file-name prefixes, most wanted first; Regular/Medium/Book weights only
  static const std::vector<std::vector<std::string>> wanted = {
      {"NotoSansCJK-Medium", "NotoSansCJK-Regular", "NotoSansCJKjp-Regular", "SourceHanSans-Regular", "NotoSansJP-Regular", "YuGothM", "msgothic"},
      {"NotoSansCJKsc-Regular", "NotoSansSC-Regular", "msyh", "wqy-microhei", "wqy-zenhei", "DroidSansFallbackFull", "DroidSansFallback"},
      {"NotoSansCJKkr-Regular", "NotoSansKR-Regular", "malgun", "NanumGothic"},
      {"NotoSansArabic-Medium", "NotoSansArabic-Regular", "NotoNaskhArabic-Regular", "segoeui", "tahoma"},
      {"NotoSansHebrew-Regular", "DejaVuSans"},
      {"NotoSansDevanagari-Regular", "Nirmala"},
      {"NotoSansThai-Regular", "LeelawUI", "leelawui"},
      {"NotoSansBengali-Regular"},
      {"NotoSansSymbols2-Regular", "seguisym"}};
  std::vector<std::string> dirs;
#ifdef _WIN32
  if (const char* w = getenv("WINDIR")) dirs.push_back(std::string(w) + "/Fonts");
  if (const char* l = getenv("LOCALAPPDATA")) dirs.push_back(std::string(l) + "/Microsoft/Windows/Fonts");
#else
  dirs = {"/usr/share/fonts", "/usr/local/share/fonts"};
  if (const char* h = getenv("HOME")) dirs.push_back(std::string(h) + "/.local/share/fonts"), dirs.push_back(std::string(h) + "/.fonts");
#endif
  std::map<std::string, std::string> byStem;   // file stem -> path (first seen)
  for (auto& d : dirs) {
    std::error_code ec;
    if (!fs::is_directory(d, ec)) continue;
    for (auto it = fs::recursive_directory_iterator(d, fs::directory_options::skip_permission_denied, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (ec) break;
      if (it.depth() > 4) it.disable_recursion_pending();
      if (!it->is_regular_file(ec)) continue;
      std::string ext = it->path().extension().string();
      std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
      if (ext != ".ttf" && ext != ".otf" && ext != ".ttc") continue;
      byStem.try_emplace(it->path().stem().string(), it->path().string());
    }
  }
  int n = 0;
  std::set<std::string> used;
  for (auto& group : wanted)
    for (auto& stem : group) {
      auto it = byStem.find(stem);
      if (it == byStem.end() || used.count(it->second)) continue;
      used.insert(it->second);
      if (Rml::LoadFontFace(it->second, true)) {
        n++;
        KLOG("ui: system fallback font %s", it->second.c_str());
      }
      break;
    }
  return n;
}

// ---- IME --------------------------------------------------------------------------------------------------------------------
// The SDL backend's TextInputMethodEditor (RmlUi 6.3 Backends/RmlUi_Platform_SDL.cpp, MIT) for SDL2's events.
namespace {
class Ime final : public Rml::TextInputHandler {
 public:
  Rml::TextInputContext* ctx = nullptr;
  int start = 0, end = 0;
  void OnActivate(Rml::TextInputContext* c) override { ctx = c, start = end = 0; }
  void OnDeactivate(Rml::TextInputContext* c) override {
    if (ctx == c) ctx = nullptr;
  }
  void OnDestroy(Rml::TextInputContext* c) override {
    if (ctx == c) ctx = nullptr;
  }
  void edit(const std::string& text, int evStart, int evLength) {
    if (!ctx) return;
    int length = (int)Rml::StringUtilities::LengthUTF8(text);
    bool composing = start != end;
    if (!composing) ctx->GetSelectionRange(start, end);
    if (composing || length > 0) ctx->SetText(text, start, end);
    end = start + length;
    ctx->SetCompositionRange(start, end);
    if (length > 0 && evStart >= 0 && evLength > 0) ctx->SetSelectionRange(start + evStart, start + evStart + evLength);
    else if (length > 0 && evStart >= 0) ctx->SetCursorPosition(start + evStart);
    else if (composing) ctx->SetCursorPosition(end);
    if (composing && length == 0) {   // committed (SDL sends the committed text as a separate text input event)
      ctx->CommitComposition(Rml::StringView());
      start = end = 0;
    }
  }
};
Ime& ime() {
  static Ime* i = new Ime();
  return *i;
}
}  // namespace
void imeEdit(const std::string& text, int start, int length) { ime().edit(text, start, length); }
void imeCaret(float x, float y, float lineHeight) {
  SDL_Rect r{(int)x, (int)y, 1, std::max(1, (int)lineHeight)};
  SDL_SetTextInputRect(&r);
}
Rml::TextInputHandler* imeHandler() { return &ime(); }

// ---- commands ---------------------------------------------------------------------------------------------------------------
void registerText() {
  auto fail = [](const std::string& m) { return json{{"error", m}}; };
  registerCommand("lang.missing", "lang.missing [code|all]: strings without a translation, translations no English key has, placeholders that differ", [fail](auto& a) -> json {
    std::string code = a.size() > 1 ? a[1] : ui::language();
    if (code != "all") return missing(code);
    json r = json::object();
    for (auto& c : ui::languages())
      if (c != "en") {
        json m = missing(c);
        r[c] = {{"translated", m["translated"]}, {"strings", m["strings"]}, {"missing", m["missing"].size()}, {"unused", m["unused"].size()}, {"placeholders", m["placeholders"].size()}};
      }
    return r;
  });
  registerCommand("lang.export", "lang.export <code> <file.csv|file.po>: the strings for translators (key, English, translation)", [fail](auto& a) -> json {
    if (a.size() < 3) return fail("lang.export <code> <file.csv|file.po>");
    std::string err;
    if (!exportTable(a[1], a[2], err)) return fail(err);
    return json{{"written", a[2]}, {"strings", missing(a[1])["strings"]}};
  });
  registerCommand("lang.import", "lang.import <file.csv|file.po> <code> [out.json]: merge filled translations (default: the project's data/lang/<code>.json)", [fail](auto& a) -> json {
    if (a.size() < 3) return fail("lang.import <file.csv|file.po> <code> [out.json]");
    std::string err;
    int n = 0;
    if (!importTable(a[1], a[2], a.size() > 3 ? a[3] : "", n, err)) return fail(err);
    if (a[2] == ui::language()) ui::setLanguage(a[2]);   // (reload)
    return json{{"imported", n}};
  });
  registerCommand("lang.format", "lang.format <code> <message> [name=value...]: try a message (\"{n, plural, one {# ship} other {# ships}}\" n=3)", [fail](auto& a) -> json {
    if (a.size() < 3) return fail("lang.format <code> <message> [name=value...]");
    json args = json::object();
    for (size_t i = 3; i < a.size(); i++)
      if (size_t eq = a[i].find('='); eq != std::string::npos) args[a[i].substr(0, eq)] = a[i].substr(eq + 1);
    return json{{"text", format(a[2], args, a[1])}};
  });
  registerCommand("lang.plural", "lang.plural <code> <n>: the plural category of n", [fail](auto& a) -> json {
    if (a.size() < 3) return fail("lang.plural <code> <n>");
    return json{{"category", pluralCategory(a[1], std::atof(a[2].c_str()))}};
  });
  // IME tests: the events an input method sends, through SDL's queue
  registerCommand("ime.compose", "ime.compose <text> [cursor]: an IME composition update (tests; the focused UI text field shows it)", [fail](auto& a) -> json {
    if (a.size() < 2) return fail("ime.compose <text> [cursor]");
    SDL_Event e{};
    e.type = SDL_TEXTEDITING;
    snprintf(e.edit.text, sizeof e.edit.text, "%s", a[1].c_str());
    e.edit.start = a.size() > 2 ? std::atoi(a[2].c_str()) : (int)Rml::StringUtilities::LengthUTF8(e.edit.text);
    e.edit.length = 0;
    SDL_PushEvent(&e);
    return json{{"composing", e.edit.text}};
  });
  registerCommand("ime.commit", "ime.commit <text>: an IME commit (composition ends, the text is typed)", [fail](auto& a) -> json {
    if (a.size() < 2) return fail("ime.commit <text>");
    SDL_Event e{};
    e.type = SDL_TEXTEDITING;
    SDL_PushEvent(&e);
    SDL_Event t{};
    t.type = SDL_TEXTINPUT;
    snprintf(t.text.text, sizeof t.text.text, "%s", a[1].c_str());
    SDL_PushEvent(&t);
    return json{{"committed", t.text.text}};
  });
}
}  // namespace kosmos::text
