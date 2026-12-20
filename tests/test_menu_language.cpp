// SPDX-License-Identifier: GPL-2.0-or-later
// From the checkout root, with a C++20 compiler on Linux or MSYS2 CLANG64:
// c++ -std=c++20 -O2 -Wall -Wextra -Werror -I. -Igpu/shim tests/test_menu_language.cpp gpu/shim/bbport_settings.cpp gpu/shim/bbport_menu_es.cpp gpu/shim/bbport_menu_more.cpp -o test_menu_language
#include "gpu/shim/bbport_settings.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
using Language = BbSettings::MenuLanguage;

static void Require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

static void Env(const char* key, const char* value) {
#ifdef _WIN32
    Require(_putenv_s(key, value) == 0, key);
#else
    Require((*value ? setenv(key, value, 1) : unsetenv(key)) == 0, key);
#endif
}

struct TestIni {
    const fs::path folder = fs::temp_directory_path() / ("octr-language-" + std::to_string(std::random_device{}()));
    const std::string path = (folder / "settings.ini").string();
    TestIni() { Require(fs::create_directory(folder), "Cannot reserve a new test folder"); }
    ~TestIni() {
        std::error_code ignored;
        for (const char* suffix : {"", ".tmp", ".lock"}) fs::remove(path + suffix, ignored);
        fs::remove(folder, ignored);
    }
    void write(const char* text) const {
        std::ofstream output(path);
        output << text;
        output.close();
        Require(bool(output), "Cannot write temporary settings");
    }
    void expect(const std::string& code) const {
        std::ifstream input(path);
        int count = 0;
        for (std::string line; std::getline(input, line);) {
            if (!line.starts_with("menu_language=")) continue;
            Require(line == "menu_language=" + code, "Unexpected saved setting " + line);
            ++count;
        }
        Require(count == 1, "Expected exactly one saved menu preference");
    }
};

int main() try {
    const TestIni ini;
    Env("BB_CONFIG", ini.path.c_str());
    Env("BB_LAUNCHER_CONFIG", "");
    Env("BB_LANGUAGE", "2"); // French game text must not override the user's menu locale.
    auto& settings = BbSettings::Get();
    const struct { const char* locale; Language language; } cases[] = {
        {"es-MX", Language::Spanish}, {"pt_BR", Language::Portuguese}, {"ru", Language::Russian},
        {"fr", Language::French}, {"de", Language::German}, {"it", Language::Italian},
        {"en", Language::English}, {"ja-JP", Language::English},
    };
    ini.write("volume=61\n");
    for (const auto& [locale, language] : cases) {
        Env("BB_MENU_LANGUAGE", locale);
        BbSettings::Load();
        Require(settings.menu_language == language, std::string("Failed locale ") + locale);
        settings.show_fps = !settings.show_fps;
        BbSettings::Save();
        ini.expect("auto");
    }
    Env("BB_MENU_LANGUAGE", "de");
    ini.write("menu_language=es\n");
    BbSettings::Load();
    Require(settings.menu_language == Language::Spanish, "Saved Spanish should override German");
    settings.volume = 37;
    BbSettings::Save();
    ini.expect("es");
    Env("BB_MENU_LANGUAGE", "it");
    BbSettings::Load();
    Require(settings.menu_language == Language::Spanish, "Saved preference lost after locale change");
    ini.write("menu_language=auto\n");
    BbSettings::Refresh(true);
    Require(settings.menu_language == Language::Italian, "Switch to auto did not follow Italian");
    ini.write("menu_language=fr\n");
    BbSettings::Refresh(true);
    Require(settings.menu_language == Language::French, "Live manual change ignored");
    ini.write("volume=37\n");
    BbSettings::Refresh(true);
    Require(settings.menu_language == Language::Italian, "Removing the override did not restore auto");
    Env("BB_MENU_LANGUAGE", "");
    Env("BB_LANGUAGE", "");
#ifdef _WIN32
    BbSettings::Load();
    const auto desktop = settings.menu_language.load();
    Env("BB_MENU_LANGUAGE", "auto");
    BbSettings::Load();
    Require(settings.menu_language == desktop, "Auto and first-run Windows preferences differ");
#else
    Env("OCTR_ORIGINAL_LC_ALL", "");
    Env("LANGUAGE", "");
    Env("LANG", "pt_BR.UTF-8");
    Env("LC_MESSAGES", "fr_FR.UTF-8");
    Env("LC_ALL", "es_MX.UTF-8");
    BbSettings::Load();
    Require(settings.menu_language == Language::Spanish, "LC_ALL should take precedence");
    Env("LC_ALL", "");
    BbSettings::Load();
    Require(settings.menu_language == Language::French, "LC_MESSAGES should precede LANG");
    Env("LC_MESSAGES", "");
    BbSettings::Load();
    Require(settings.menu_language == Language::Portuguese, "Missing LANG fallback");
    Env("BB_MENU_LANGUAGE", "auto");
    Env("LC_ALL", "C.UTF-8");
    Env("OCTR_ORIGINAL_LC_ALL", "de_DE.UTF-8");
    BbSettings::Load();
    Require(settings.menu_language == Language::German, "Wrapper locale hid the Linux desktop language");
    // An inherited launcher or desktop locale must not mask the LANGUAGE fallback.
    for (const char* key : {"BB_MENU_LANGUAGE", "BB_LANGUAGE", "OCTR_ORIGINAL_LC_ALL", "LC_ALL", "LC_MESSAGES"})
        Env(key, "");
    Env("LANG", "C.UTF-8");
    Env("LANGUAGE", "es");
    BbSettings::Load();
    Require(settings.menu_language == Language::Spanish, "C.UTF-8 masked LANGUAGE=es");
    Env("LANGUAGE", "ja:it");
    BbSettings::Load();
    Require(settings.menu_language == Language::Italian, "Unsupported language hid the next choice");
    Env("LANGUAGE", "en:es");
    BbSettings::Load();
    Require(settings.menu_language == Language::English, "An explicit English choice should win");
#endif
    std::puts("PASS: Insert menu language, automatic defaults, manual overrides and live reload");
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL: %s\n", error.what());
    return 1;
}
