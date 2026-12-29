// SPDX-License-Identifier: AGPL-3.0-only
// test_lang.cpp — ports all 10 upstream tests from src/lang.rs plus full 54-table verification.
#include <rustdesk/lang.hpp>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <regex>
#include <string>
#include <string_view>

namespace {

int g_failures = 0;

void require(bool cond, const char* expr, int line, const std::string& detail = {}) {
    if (!cond) {
        std::cerr << "FAIL line " << line << ": " << expr;
        if (!detail.empty()) std::cerr << " (" << detail << ")";
        std::cerr << "\n";
        ++g_failures;
    }
}

#define REQUIRE(cond) require((cond), #cond, __LINE__)
#define REQUIRE_MSG(cond, msg) require((cond), #cond, __LINE__, (msg))

size_t count_occurrences(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return 0;
    size_t count = 0;
    size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string_view::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

void test_extract_placeholders() {
    using rustdesk::lang::extract_placeholder;
    {
        auto [k, v] = extract_placeholder("");
        REQUIRE(k.empty() && !v.has_value());
    }
    {
        auto [k, v] = extract_placeholder("{3} sessions");
        REQUIRE(k == "{} sessions" && v.has_value() && *v == "3");
    }
    {
        auto [k, v] = extract_placeholder(" } { ");
        REQUIRE(k == " } { " && !v.has_value());
    }
    {
        auto [k, v] = extract_placeholder("{} sessions");
        REQUIRE(k == "{} sessions" && v.has_value() && v->empty());
    }
    {
        auto [k, v] = extract_placeholder("{2} times {4} makes {8}");
        REQUIRE(k == "{} times {4} makes {8}" && v.has_value() && *v == "2");
    }
}

void test_resolve_lang_rules() {
    using rustdesk::lang::resolve_lang;

    // Forces English for CJK when cjk_fallback=true
    REQUIRE(resolve_lang("", "zh_CN", true) == "en");
    REQUIRE(resolve_lang("", "ja-JP", true) == "en");
    REQUIRE(resolve_lang("", "ko_KR", true) == "en");
    REQUIRE(resolve_lang("zh-cn", "en-US", true) == "en");

    // Preserves CJK when cjk_fallback=false
    REQUIRE(resolve_lang("zh-cn", "en-US", false) == "zh-cn");
    REQUIRE(resolve_lang("", "zh_TW", false) == "zh-tw");
    REQUIRE(resolve_lang("", "ja-JP", false) == "ja");

    // Portuguese CLDR inheritance
    REQUIRE(resolve_lang("", "pt-PT", false) == "pt-pt");
    REQUIRE(resolve_lang("", "pt_PT", false) == "pt-pt");
    REQUIRE(resolve_lang("", "pt-BR", false) == "pt-br");
    REQUIRE(resolve_lang("", "pt_BR", false) == "pt-br");
    REQUIRE(resolve_lang("", "pt-AO", false) == "pt-pt");
    REQUIRE(resolve_lang("", "pt-MZ", false) == "pt-pt");

    // Kazakh and Georgian country-code tables
    REQUIRE(resolve_lang("", "kk_KZ.UTF-8", false) == "kz");
    REQUIRE(resolve_lang("", "kk-KZ", false) == "kz");
    REQUIRE(resolve_lang("", "ka_GE.UTF-8", false) == "ge");
    REQUIRE(resolve_lang("", "ka-GE", false) == "ge");

    // Norwegian no/nn -> nb
    REQUIRE(resolve_lang("", "no_NO.UTF-8", false) == "nb");
    REQUIRE(resolve_lang("", "nn-NO", false) == "nb");
    REQUIRE(resolve_lang("", "nb-NO", false) == "nb");

    // Legacy Android codes iw/in -> he/id
    REQUIRE(resolve_lang("", "iw_IL", false) == "he");
    REQUIRE(resolve_lang("", "in_ID", false) == "id");
    REQUIRE(resolve_lang("", "he-IL", false) == "he");
    REQUIRE(resolve_lang("", "id-ID", false) == "id");

    // Traditional Chinese for Hong Kong, Macao, Hant
    REQUIRE(resolve_lang("", "zh_HK.UTF-8", false) == "zh-tw");
    REQUIRE(resolve_lang("", "zh-Hant-HK", false) == "zh-tw");
    REQUIRE(resolve_lang("", "zh-Hant", false) == "zh-tw");
    REQUIRE(resolve_lang("", "zh_MO", false) == "zh-tw");
    REQUIRE(resolve_lang("", "zh-Hans-HK", false) == "zh-cn");
}

void test_all_tables_integrity() {
    auto tables = rustdesk::lang::all_tables();
    REQUIRE(tables.size() == 54);
    REQUIRE(rustdesk::lang::langs().size() == 54);

    for (const auto* t : tables) {
        REQUIRE(t != nullptr);
        REQUIRE_MSG(t->size >= 100, std::string(t->module_name));
        // Verify strict ascending key sort required by binary search.
        for (size_t i = 1; i < t->size; ++i) {
            REQUIRE_MSG(t->entries[i - 1].key < t->entries[i].key,
                        std::string(t->module_name) + " unsorted at " + std::string(t->entries[i].key));
        }
    }
}

void test_upstream_placeholder_invariants() {
    using namespace rustdesk::lang::detail;
    // Upstream test_translations_keep_the_placeholder_of_their_key
    for (const auto* t : {&table_ru(), &table_sc(), &table_vi()}) {
        for (size_t i = 0; i < t->size; ++i) {
            const auto& e = t->entries[i];
            if (e.key.find("{}") != std::string_view::npos && !e.value.empty()) {
                REQUIRE_MSG(e.value.find("{}") != std::string_view::npos,
                            std::string(t->module_name) + ": " + std::string(e.key));
            }
        }
    }

    // Upstream test_translations_keep_the_placeholders_of_their_english_text
    const auto& en = table_en();
    for (const auto* t : {&table_fa(), &table_nl(), &table_sc()}) {
        for (size_t i = 0; i < t->size; ++i) {
            const auto& e = t->entries[i];
            if (e.value.empty()) continue;
            auto en_val = en.get(e.key);
            std::string_view english = (en_val && !en_val->empty()) ? *en_val : e.key;
            REQUIRE_MSG(count_occurrences(english, "{}") == count_occurrences(e.value, "{}"),
                        std::string(t->module_name) + ": " + std::string(e.key));
        }
    }

    // Upstream test_translations_spell_the_app_name_as_rustdesk
    const std::regex re(R"(\brus?t?desk\b)", std::regex_constants::icase);
    for (const auto* t : {&table_da(), &table_el(), &table_es(), &table_nl(), &table_uk()}) {
        for (size_t i = 0; i < t->size; ++i) {
            const std::string val(t->entries[i].value);
            for (std::sregex_iterator it(val.begin(), val.end(), re), end; it != end; ++it) {
                REQUIRE_MSG(it->str() == "RustDesk",
                            std::string(t->module_name) + ": " + std::string(t->entries[i].key) + " -> " + it->str());
            }
        }
    }

    // Upstream test_id_input_tips_show_the_syntax_the_id_field_accepts
    const std::regex query_re(R"(\?(\w+)=)");
    for (const auto* t : {&table_ca(), &table_da(), &table_es(), &table_hr()}) {
        for (std::string_view key : {"id_input_tip", "web_id_input_tip"}) {
            auto v = t->get(key);
            REQUIRE(v.has_value());
            if (!v || v->empty()) continue;
            const std::string val(*v);
            REQUIRE_MSG(val.find("?key=") != std::string::npos, std::string(t->module_name) + ":" + std::string(key));
            REQUIRE_MSG(val.find("<id>@public") != std::string::npos, std::string(t->module_name) + ":" + std::string(key));
            for (std::sregex_iterator it(val.begin(), val.end(), query_re), end; it != end; ++it) {
                REQUIRE((*it)[1].str() == "key");
            }
        }
    }
}

void test_translate_and_app_name_substitution() {
    using rustdesk::lang::translate_locale_with;

    // English lookup + fallback
    REQUIRE(translate_locale_with("ID/Relay Server", "", "en-US", false) == "ID/Relay server");
    REQUIRE(translate_locale_with("Unmapped Key {42}", "", "en-US", false) == "Unmapped Key 42");

    // Custom app name substitution and anti-duplication guard (#845)
    const std::string s1 = translate_locale_with("connecting_status", "", "en-US", false, "CppDesk");
    REQUIRE(s1.find("CppDesk") != std::string::npos);
    REQUIRE(s1.find("RustDesk") == std::string::npos);

    const std::string s2 = translate_locale_with("connecting_status", "", "en-US", false, "RustDesk-Admin");
    REQUIRE(s2.find("RustDesk-Admin") != std::string::npos);
    REQUIRE(s2.find("RustDesk-Admin-Admin") == std::string::npos);

    // Non-English lookup
    const std::string de_pw = translate_locale_with("Password", "", "de-DE", false);
    REQUIRE(de_pw == "Passwort");
    const std::string fr_pw = translate_locale_with("Password", "", "fr-FR", false);
    REQUIRE(!fr_pw.empty() && fr_pw != "Password");
}

}  // namespace

int main() {
    test_extract_placeholders();
    test_resolve_lang_rules();
    test_all_tables_integrity();
    test_upstream_placeholder_invariants();
    test_translate_and_app_name_substitution();
    if (g_failures != 0) {
        std::cerr << g_failures << " lang test failure(s)\n";
        return 1;
    }
    std::cout << "test_lang_modern: all 54 locale tables & upstream tests passed.\n";
    return 0;
}
