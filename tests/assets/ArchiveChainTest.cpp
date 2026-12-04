// The archive chain: order, custom patch names, locales, overrides, missing archives. Folder listings
// only: no file on disk.

#include "wxl/host/assets/ArchiveChain.hpp"

#include <doctest/doctest.h>

#include <ostream>
#include <string>
#include <vector>

using namespace wxl::host::assets;

namespace {

    std::vector<ListedEntry> Files(std::initializer_list<const char*> names) {
        std::vector<ListedEntry> out;
        for (const char* name : names) {
            out.push_back({name, false});
        }
        return out;
    }

    std::vector<std::string> Order(const ChainPlan& plan) {
        std::vector<std::string> out;
        for (const PlannedSource& source : plan.sources) {
            out.push_back(source.relativePath + (source.viewPrefix.empty() ? "" : " view"));
        }
        return out;
    }

    // A complete 3.3.5a data folder, as the installer leaves it.
    const std::vector<ListedEntry> kStockRoot =
        Files({"common.MPQ", "common-2.MPQ", "expansion.MPQ", "lichking.MPQ", "patch.MPQ", "patch-2.MPQ", "patch-3.MPQ"});
    const std::vector<ListedEntry> kStockFrench =
        Files({"locale-frFR.MPQ", "speech-frFR.MPQ", "expansion-locale-frFR.MPQ", "lichking-locale-frFR.MPQ",
               "expansion-speech-frFR.MPQ", "lichking-speech-frFR.MPQ", "patch-frFR.MPQ", "patch-frFR-2.MPQ",
               "patch-frFR-3.MPQ", "base-frFR.MPQ", "backup-frFR.MPQ", "realmlist.wtf"});

} // namespace

TEST_CASE("the stock chain: numbered patches first, then the general ones, then the base archives") {
    const auto plan = PlanChain(kStockRoot, kStockFrench, "frFR", PatchNames::SingleCharacter);
    REQUIRE(plan);
    const std::vector<std::string> expected = {
        "patch-3.MPQ",
        "patch-2.MPQ",
        "frFR\\patch-frFR-3.MPQ",
        "frFR\\patch-frFR-2.MPQ",
        "patch.MPQ",
        "frFR\\patch-frFR.MPQ",
        "expansion.MPQ",
        "lichking.MPQ",
        "common.MPQ",
        "common-2.MPQ",
        "frFR\\locale-frFR.MPQ",
        "frFR\\speech-frFR.MPQ",
        "frFR\\expansion-locale-frFR.MPQ",
        "frFR\\lichking-locale-frFR.MPQ",
        "frFR\\expansion-speech-frFR.MPQ",
        "frFR\\lichking-speech-frFR.MPQ",
    };
    CHECK(Order(plan.value()) == expected);
    // base-frFR.MPQ and backup-frFR.MPQ belong to the installer: never mounted.
}

TEST_CASE("custom patches sort by name, letters above digits, case ignored") {
    auto root = kStockRoot;
    for (const char* name : {"patch-A.MPQ", "Patch-z.MPQ", "patch-9.MPQ", "patch-_.MPQ"}) {
        root.push_back({name, false});
    }
    const auto plan = PlanChain(root, kStockFrench, "frFR", PatchNames::SingleCharacter);
    REQUIRE(plan);
    const std::vector<std::string> order = Order(plan.value());
    REQUIRE(order.size() >= 6);
    // Folded to lower case, then descending bytes: 'z' > 'a' > '_' > '9' > '3' > '2'.
    CHECK(order[0] == "Patch-z.MPQ");
    CHECK(order[1] == "patch-A.MPQ");
    CHECK(order[2] == "patch-_.MPQ");
    CHECK(order[3] == "patch-9.MPQ");
    CHECK(order[4] == "patch-3.MPQ");
    CHECK(order[5] == "patch-2.MPQ");
}

TEST_CASE("one character after patch- unless any name is allowed") {
    auto root = kStockRoot;
    root.push_back({"patch-Interface.MPQ", true});
    root.push_back({"patch-M.MPQ", true});
    const auto strict = PlanChain(root, kStockFrench, "frFR", PatchNames::SingleCharacter);
    REQUIRE(strict);
    CHECK(Order(strict.value())[0] == "patch-M.MPQ");
    CHECK(Order(strict.value())[1] == "patch-3.MPQ");
    const auto wide = PlanChain(root, kStockFrench, "frFR", PatchNames::AnyName);
    REQUIRE(wide);
    const std::vector<std::string> order = Order(wide.value());
    CHECK(order[0] == "patch-M.MPQ");
    CHECK(order[1] == "patch-Interface.MPQ");
    CHECK(wide.value().sources[0].isFolder);
    CHECK(order[2] == "patch-3.MPQ");
}

TEST_CASE("locale patches sort with the general ones on their path: below them in frFR, above in ruRU") {
    const auto russian = PlanChain(kStockRoot,
                                   Files({"locale-ruRU.MPQ", "speech-ruRU.MPQ", "patch-ruRU-2.MPQ", "patch-ruRU.MPQ"}),
                                   "ruRU", PatchNames::SingleCharacter);
    REQUIRE(russian);
    const std::vector<std::string> order = Order(russian.value());
    // "ruru\patch-ruru-2.mpq" > "patch-3.mpq" because 'r' > 'p'.
    CHECK(order[0] == "ruRU\\patch-ruRU-2.MPQ");
    CHECK(order[1] == "patch-3.MPQ");
    CHECK(order[2] == "patch-2.MPQ");
    CHECK(order[3] == "patch.MPQ");
    CHECK(order[4] == "ruRU\\patch-ruRU.MPQ");
}

TEST_CASE("alternate.MPQ sits above the patches, under the alternate views of the patches") {
    auto root = kStockRoot;
    root.push_back({"alternate.MPQ", false});
    const auto plan = PlanChain(root, kStockFrench, "frFR", PatchNames::SingleCharacter);
    REQUIRE(plan);
    const std::vector<std::string> order = Order(plan.value());
    CHECK(order[0] == "patch-3.MPQ view");
    CHECK(order[5] == "frFR\\patch-frFR.MPQ view");
    CHECK(order[6] == "alternate.MPQ");
    CHECK(order[7] == "patch-3.MPQ");
    CHECK(plan.value().sources[0].tier == SourceTier::Override);
    CHECK(plan.value().sources[0].viewPrefix == "alternate\\");
}

TEST_CASE("the Chinese locales get the alternate views without alternate.MPQ") {
    const auto plan = PlanChain(Files({"common.MPQ", "patch.MPQ"}), Files({"locale-zhCN.MPQ", "speech-zhCN.MPQ"}),
                                "zhCN", PatchNames::SingleCharacter);
    REQUIRE(plan);
    const std::vector<std::string> expected = {"patch.MPQ view", "patch.MPQ", "common.MPQ", "zhCN\\locale-zhCN.MPQ",
                                               "zhCN\\speech-zhCN.MPQ"};
    CHECK(Order(plan.value()) == expected);
}

TEST_CASE("a missing required archive stops the mount; a missing optional one is skipped") {
    const auto noCommon = PlanChain(Files({"patch.MPQ"}), kStockFrench, "frFR", PatchNames::AnyName);
    CHECK_FALSE(noCommon);
    const auto noSpeech = PlanChain(kStockRoot, Files({"locale-frFR.MPQ"}), "frFR", PatchNames::AnyName);
    CHECK_FALSE(noSpeech);
    const auto minimal = PlanChain(Files({"common.MPQ"}), Files({"locale-frFR.MPQ", "speech-frFR.MPQ"}), "frFR",
                                   PatchNames::AnyName);
    REQUIRE(minimal);
    CHECK(minimal.value().sources.size() == 3);
}

TEST_CASE("the locale falls back to the next one that has its archives") {
    const std::vector<std::string> available = {"frFR", "ruRU"};
    CHECK(ChooseLocale("frFR", available).value() == "frFR");
    CHECK(ChooseLocale("FRFR", available).value() == "frFR");
    // deDE is missing: the next known locales after it are enGB, enUS, esES, then frFR.
    CHECK(ChooseLocale("deDE", available).value() == "frFR");
    // After ruRU, the list wraps around.
    const std::vector<std::string> german = {"deDE"};
    CHECK(ChooseLocale("ruRU", german).value() == "deDE");
    CHECK(ChooseLocale("", std::vector<std::string>{"enUS"}).value() == "enUS");
    CHECK_FALSE(ChooseLocale("enUS", std::vector<std::string>{}));
}
