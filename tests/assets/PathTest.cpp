// Game paths: normalisation and patterns.

#include "wxl/host/assets/Path.hpp"

#include <doctest/doctest.h>

#include <ostream>

using wxl::host::assets::MatchPattern;
using wxl::host::assets::NormalizePath;

TEST_CASE("a path folds case and separators, and loses its leading separators") {
    CHECK(NormalizePath("Interface/Glues/Models/UI_MainMenu.M2") == "interface\\glues\\models\\ui_mainmenu.m2");
    CHECK(NormalizePath("\\\\DBFilesClient\\Spell.dbc") == "dbfilesclient\\spell.dbc");
    CHECK(NormalizePath("") == "");
    // Bytes above ASCII are kept: the archive hash folds ASCII only.
    CHECK(NormalizePath("Sound\\\xC3\x89t\xC3\xA9.wav") == "sound\\\xC3\x89t\xC3\xA9.wav");
    // Repeated separators stay: they hash differently.
    CHECK(NormalizePath("a\\\\b") == "a\\\\b");
}

TEST_CASE("a pattern matches with * and ?, whatever its case and separators") {
    CHECK(MatchPattern("shaders\\pixel\\ps_3_0\\model2.bls", "Shaders/Pixel/ps_3_0/*.bls"));
    CHECK(MatchPattern("shaders\\pixel\\ps_3_0\\model2.bls", "*"));
    CHECK(MatchPattern("patch-3.mpq", "patch-?.mpq"));
    CHECK_FALSE(MatchPattern("patch-30.mpq", "patch-?.mpq"));
    CHECK(MatchPattern("patch-interface.mpq", "patch-*.mpq"));
    CHECK(MatchPattern("patch-.mpq", "patch-*.mpq"));
    CHECK_FALSE(MatchPattern("patch.mpq", "patch-*.mpq"));
    CHECK(MatchPattern("a\\b\\c.txt", "a\\*\\c.txt"));
    CHECK(MatchPattern("abcabd", "*abd"));
    CHECK_FALSE(MatchPattern("abc", "abcd"));
    CHECK(MatchPattern("", "*"));
    CHECK_FALSE(MatchPattern("", "?"));
}
