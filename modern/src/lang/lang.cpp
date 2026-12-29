// SPDX-License-Identifier: AGPL-3.0-only
// lang.cpp — translation of modern src/lang.rs (commit 8cf2266).
#include <rustdesk/lang.hpp>

#include <hbb_common/config.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace rustdesk::lang {

namespace {

std::string to_lower_ascii(std::string_view s) {
    std::string out(s.size(), '\0');
    for (size_t i = 0; i < s.size(); ++i) {
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
    }
    return out;
}

std::string replace_all(std::string s, std::string_view from, std::string_view to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::string apply_substitutions(std::string_view raw,
                                std::string_view key_name,
                                const std::optional<std::string>& placeholder_value,
                                std::string_view app_name) {
    std::string s(raw);
    if (placeholder_value.has_value()) {
        s = replace_all(std::move(s), "{}", *placeholder_value);
    }
    const bool is_default_rustdesk = (app_name.empty() || app_name == "RustDesk");
    if (!is_default_rustdesk) {
        if (s.find("RustDesk") != std::string::npos &&
            !key_name.starts_with("upgrade_rustdesk_server_pro") &&
            key_name != "powered_by_me") {
            if (app_name.find("RustDesk") == std::string_view::npos) {
                s = replace_all(std::move(s), "RustDesk", app_name);
            } else {
                // Avoid duplicating "RustDesk" inside an app_name like "RustDesk-Admin".
                constexpr std::string_view kPlaceholder = "#A-P-P-N-A-M-E#";
                if (s.find(kPlaceholder) == std::string::npos) {
                    s = replace_all(std::move(s), app_name, kPlaceholder);
                    s = replace_all(std::move(s), "RustDesk", app_name);
                    s = replace_all(std::move(s), kPlaceholder, app_name);
                }
            }
        }
    }
    return s;
}

}  // namespace

std::optional<std::string_view> LangTable::get(std::string_view key) const {
    const auto* begin = entries;
    const auto* end = entries + size;
    const auto* it = std::lower_bound(
        begin, end, key,
        [](const LangEntry& e, std::string_view k) { return e.key < k; });
    if (it != end && it->key == key) {
        return it->value;
    }
    return std::nullopt;
}

std::span<const LangInfo> langs() {
    static constexpr LangInfo kLangs[] = {
        {"en", "English"},
        {"it", "Italiano"},
        {"fr", "Fran\xc3\xa7""ais"},
        {"de", "Deutsch"},
        {"nl", "Nederlands"},
        {"nb", "Norsk bokm\xc3\xa5l"},
        {"zh-cn", "\xe7\xae\x80\xe4\xbd\x93\xe4\xb8\xad\xe6\x96\x87"},
        {"zh-tw", "\xe7\xb9\x81\xe9\xab\x94\xe4\xb8\xad\xe6\x96\x87"},
        {"pt-pt", "Portugu\xc3\xaas (Portugal)"},
        {"pt-br", "Portugu\xc3\xaas (Brasil)"},
        {"es", "Espa\xc3\xb1ol"},
        {"et", "Eesti keel"},
        {"eu", "Euskara"},
        {"hu", "Magyar"},
        {"bg", "\xd0\x91\xd1\x8a\xd0\xbb\xd0\xb3\xd0\xb0\xd1\x80\xd1\x81\xd0\xba\xd0\xb8"},
        {"be", "\xd0\x91\xd0\xb5\xd0\xbb\xd0\xb0\xd1\x80\xd1\x83\xd1\x81\xd0\xba\xd0\xb0\xd1\x8f"},
        {"ru", "\xd0\xa0\xd1\x83\xd1\x81\xd1\x81\xd0\xba\xd0\xb8\xd0\xb9"},
        {"sk", "Sloven\xc4\x8dina"},
        {"id", "Indonesia"},
        {"cs", "\xc4\x8ce\xc5\xa1tina"},
        {"da", "Dansk"},
        {"eo", "Esperanto"},
        {"tr", "T\xc3\xbcrk\xc3\xa7""e"},
        {"vi", "Ti\xe1\xba\xbfng Vi\xe1\xbb\x87t"},
        {"pl", "Polski"},
        {"ja", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"},
        {"ko", "\xed\x95\x9c\xea\xb5\xad\xec\x96\xb4"},
        {"kz", "\xd2\x9a\xd0\xb0\xd0\xb7\xd0\xb0\xd2\x9b"},
        {"uk", "\xd0\xa3\xd0\xba\xd1\x80\xd0\xb0\xd1\x97\xd0\xbd\xd1\x81\xd1\x8c\xd0\xba\xd0\xb0"},
        {"ur", "\xd8\xa7\xd8\xb1\xd8\xaf\xd9\x88"},
        {"fa", "\xd9\x81\xd8\xa7\xd8\xb1\xd8\xb3\xdb\x8c"},
        {"ca", "Catal\xc3\xa0"},
        {"gl", "Galego"},
        {"el", "\xce\x95\xce\xbb\xce\xbb\xce\xb7\xce\xbd\xce\xb9\xce\xba\xce\xac"},
        {"sv", "Svenska"},
        {"sq", "Shqip"},
        {"sr", "Srpski"},
        {"th", "\xe0\xb8\xa0\xe0\xb8\xb2\xe0\xb8\xa9\xe0\xb8\xb2\xe0\xb9\x84\xe0\xb8\x97\xe0\xb8\xa2"},
        {"sl", "Sloven\xc5\xa1\xc4\x8dina"},
        {"ro", "Rom\xc3\xa2n\xc4\x83"},
        {"lt", "Lietuvi\xc5\xb3"},
        {"lv", "Latvie\xc5\xa1u"},
        {"ar", "\xd8\xa7\xd9\x84\xd8\xb9\xd8\xb1\xd8\xa8\xd9\x8a\xd8\xa9"},
        {"he", "\xd7\xa2\xd7\x91\xd7\xa8\xd7\x99\xd7\xaa"},
        {"hr", "Hrvatski"},
        {"sc", "Sardu"},
        {"ta", "\xe0\xae\xa4\xe0\xae\xae\xe0\xae\xbf\xe0\xae\xb4\xe0\xaf\x8d"},
        {"ge", "\xe1\x83\xa5\xe1\x83\x90\xe1\x83\xa0\xe1\x83\x97\xe1\x83\xa3\xe1\x83\x9a\xe1\x83\x98"},
        {"fi", "Suomi"},
        {"ml", "\xe0\xb4\xae\xe0\xb4\xb2\xe0\xb4\xaf\xe0\xb4\xbe\xe0\xb4\xb3\xe0\xb4\x82"},
        {"hi", "\xe0\xa4\xb9\xe0\xa4\xbf\xe0\xa4\x82\xe0\xa4\xa6\xe0\xa5\x80"},
        {"gu", "\xe0\xaa\x97\xe0\xab\x81\xe0\xaa\x9c\xe0\xaa\xb0\xe0\xaa\xbe\xe0\xaa\xa4\xe0\xab\x80"},
        {"az", "Az\xc9\x99rbaycan dili"},
        {"bn", "\xe0\xa6\xac\xe0\xa6\xbe\xe0\xa6\x82\xe0\xa6\xb2\xe0\xa6\xbe"},
    };
    return kLangs;
}

bool cjk_ui_unavailable() {
    // GTK3 desktop UI uses system Pango/Fontconfig, so CJK is supported everywhere.
    return false;
}

bool is_cjk_lang(std::string_view lang_or_locale) {
    const size_t sep = lang_or_locale.find_first_of("-_");
    const std::string lang = to_lower_ascii(
        sep == std::string_view::npos ? lang_or_locale : lang_or_locale.substr(0, sep));
    return lang == "zh" || lang == "ja" || lang == "ko";
}

std::string resolve_lang(std::string_view saved_lang,
                         std::string_view locale_in,
                         bool cjk_fallback) {
    const std::string locale = to_lower_ascii(locale_in);
    std::string lang = to_lower_ascii(saved_lang);
    if (cjk_fallback && is_cjk_lang(lang)) {
        return "en";
    }
    if (lang.empty()) {
        if (locale.starts_with("zh")) {
            lang = (locale.find("tw") != std::string::npos) ? "zh-tw" : "zh-cn";
            if (locale.find("hans") == std::string::npos &&
                (locale.find("hk") != std::string::npos ||
                 locale.find("mo") != std::string::npos ||
                 locale.find("hant") != std::string::npos)) {
                lang = "zh-tw";
            }
        }
    }
    if (lang.empty()) {
        if (locale.starts_with("pt")) {
            if (locale == "pt" || locale.starts_with("pt-br") || locale.starts_with("pt_br")) {
                lang = "pt-br";
            } else {
                lang = "pt-pt";
            }
        }
    }
    if (lang.empty()) {
        std::string_view lv(locale);
        const size_t dash = lv.find('-');
        if (dash != std::string_view::npos) lv = lv.substr(0, dash);
        const size_t under = lv.find('_');
        if (under != std::string_view::npos) lv = lv.substr(0, under);
        const size_t dot = lv.find('.');
        if (dot != std::string_view::npos) lv = lv.substr(0, dot);
        lang = std::string(lv);

        if (lang == "kk") {
            lang = "kz";
        } else if (lang == "ka") {
            lang = "ge";
        }
        if (lang == "iw") {
            lang = "he";
        } else if (lang == "in") {
            lang = "id";
        }
        if (lang == "no" || lang == "nn") {
            lang = "nb";
        }
    }
    if (cjk_fallback && is_cjk_lang(lang)) {
        return "en";
    }
    return lang;
}

std::pair<std::string, std::optional<std::string>> extract_placeholder(std::string_view input) {
    // Non-greedy match of first `{...}` (mirrors Regex::new(r"\{(.*?)\}")).
    const size_t open = input.find('{');
    if (open != std::string_view::npos) {
        const size_t close = input.find('}', open + 1);
        if (close != std::string_view::npos) {
            std::string value(input.substr(open + 1, close - open - 1));
            std::string name;
            name.reserve(input.size() - value.size());
            name.append(input.substr(0, open + 1));
            name.append(input.substr(close));
            return {std::move(name), std::move(value)};
        }
    }
    return {std::string(input), std::nullopt};
}

std::string get_system_locale() {
    for (const char* env_var : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        if (const char* v = std::getenv(env_var); v != nullptr && v[0] != '\0') {
            std::string loc(v);
            const size_t dot = loc.find('.');
            if (dot != std::string::npos) loc.resize(dot);
            const size_t at = loc.find('@');
            if (at != std::string::npos) loc.resize(at);
            if (loc != "C" && loc != "POSIX") {
                return loc;
            }
        }
    }
    return "en-US";
}

const LangTable& table_for_lang(std::string_view lang) {
    using namespace detail;
    if (lang == "fr") return table_fr();
    if (lang == "zh-cn") return table_cn();
    if (lang == "it") return table_it();
    if (lang == "zh-tw") return table_tw();
    if (lang == "de") return table_de();
    if (lang == "nb") return table_nb();
    if (lang == "nl") return table_nl();
    if (lang == "es") return table_es();
    if (lang == "et") return table_et();
    if (lang == "eu") return table_eu();
    if (lang == "hu") return table_hu();
    if (lang == "ru") return table_ru();
    if (lang == "eo") return table_eo();
    if (lang == "id") return table_id();
    if (lang == "br" || lang == "pt" || lang == "pt-br") return table_pt_BR();
    if (lang == "pt-pt") return table_pt_PT();
    if (lang == "tr") return table_tr();
    if (lang == "cs") return table_cs();
    if (lang == "da") return table_da();
    if (lang == "sk") return table_sk();
    if (lang == "vi") return table_vi();
    if (lang == "pl") return table_pl();
    if (lang == "ja") return table_ja();
    if (lang == "ko") return table_ko();
    if (lang == "kz") return table_kz();
    if (lang == "uk") return table_uk();
    if (lang == "fa") return table_fa();
    if (lang == "fi") return table_fi();
    if (lang == "ca") return table_ca();
    if (lang == "el") return table_el();
    if (lang == "sv") return table_sv();
    if (lang == "sq") return table_sq();
    if (lang == "sr") return table_sr();
    if (lang == "th") return table_th();
    if (lang == "sl") return table_sl();
    if (lang == "ro") return table_ro();
    if (lang == "lt") return table_lt();
    if (lang == "lv") return table_lv();
    if (lang == "ar") return table_ar();
    if (lang == "bg") return table_bg();
    if (lang == "be") return table_be();
    if (lang == "he") return table_he();
    if (lang == "hr") return table_hr();
    if (lang == "ur") return table_ur();
    if (lang == "sc") return table_sc();
    if (lang == "ta") return table_ta();
    if (lang == "ge") return table_ge();
    if (lang == "ml") return table_ml();
    if (lang == "hi") return table_hi();
    if (lang == "gu") return table_gu();
    if (lang == "gl") return table_gl();
    if (lang == "az") return table_az();
    if (lang == "bn") return table_bn();
    return table_en();
}

std::vector<const LangTable*> all_tables() {
    using namespace detail;
    return {
        &table_ar(), &table_az(), &table_be(), &table_bg(), &table_bn(),
        &table_ca(), &table_cn(), &table_cs(), &table_da(), &table_de(),
        &table_el(), &table_en(), &table_eo(), &table_es(), &table_et(),
        &table_eu(), &table_fa(), &table_fi(), &table_fr(), &table_ge(),
        &table_gl(), &table_gu(), &table_he(), &table_hi(), &table_hr(),
        &table_hu(), &table_id(), &table_it(), &table_ja(), &table_ko(),
        &table_kz(), &table_lt(), &table_lv(), &table_ml(), &table_nb(),
        &table_nl(), &table_pl(), &table_pt_BR(), &table_pt_PT(), &table_ro(),
        &table_ru(), &table_sc(), &table_sk(), &table_sl(), &table_sq(),
        &table_sr(), &table_sv(), &table_ta(), &table_th(), &table_tr(),
        &table_tw(), &table_uk(), &table_ur(), &table_vi(),
    };
}

const LangTable* find_table_by_module(std::string_view module_name) {
    for (const LangTable* t : all_tables()) {
        if (t->module_name == module_name) return t;
    }
    return nullptr;
}

std::string translate_locale_with(std::string_view raw_name,
                                  std::string_view saved_lang,
                                  std::string_view locale,
                                  bool cjk_fallback,
                                  std::string_view app_name) {
    const std::string lang = resolve_lang(saved_lang, locale, cjk_fallback);
    const LangTable& table = table_for_lang(lang);
    const auto [name, placeholder_value] = extract_placeholder(raw_name);
    if (const auto v = table.get(name); v.has_value() && !v->empty()) {
        return apply_substitutions(*v, name, placeholder_value, app_name);
    }
    if (lang != "en") {
        if (const auto v = detail::table_en().get(name); v.has_value() && !v->empty()) {
            return apply_substitutions(*v, name, placeholder_value, app_name);
        }
    }
    return apply_substitutions(name, name, placeholder_value, app_name);
}

std::string translate_locale(std::string_view name, std::string_view locale) {
    const std::string saved = hbb_common::Config2::get_option("lang");
    return translate_locale_with(name, saved, locale, cjk_ui_unavailable(), "RustDesk");
}

std::string translate(std::string_view name) {
    return translate_locale(name, get_system_locale());
}

}  // namespace rustdesk::lang
