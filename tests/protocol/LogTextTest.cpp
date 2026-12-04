// The log text helpers (wxl/host/protocol/LogText.hpp and TimingSample.hpp), in both architectures: a line is never
// cut without a trace. The log's functions cap a line at 1 024 bytes, and the periodic measurement lines are longer.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "wxl/host/protocol/LogText.hpp"
#include "wxl/host/protocol/TimingSample.hpp"

#include <string>
#include <vector>

namespace p = wxl::host::protocol;

namespace
{
    std::vector<std::string> Split(const std::string& line, size_t max = p::kLogPieceChars)
    {
        std::vector<std::string> pieces;
        p::SplitLogLine(line, [&](std::string_view piece) { pieces.emplace_back(piece); }, max);
        return pieces;
    }

    /// The pieces put back together: the marks removed, the text the same.
    std::string Joined(const std::vector<std::string>& pieces)
    {
        std::string out;
        for (size_t i = 0; i < pieces.size(); ++i)
        {
            std::string_view piece = pieces[i];
            if (i > 0) { REQUIRE(piece.substr(0, p::kContMark.size()) == p::kContMark); piece.remove_prefix(p::kContMark.size()); }
            if (i + 1 < pieces.size()) { REQUIRE(piece.substr(piece.size() - p::kMoreMark.size()) == p::kMoreMark); piece.remove_suffix(p::kMoreMark.size()); }
            out.append(piece);
        }
        return out;
    }

    std::string Formatted(const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        std::string text = p::VFormat(format, args);
        va_end(args);
        return text;
    }
}

TEST_CASE("a short line goes out whole")
{
    const auto pieces = Split("gx switch (periodic): 5 frames");
    REQUIRE(pieces.size() == 1);
    CHECK(pieces[0] == "gx switch (periodic): 5 frames");
}

TEST_CASE("a line of exactly the limit goes out whole, one byte more is cut")
{
    CHECK(Split(std::string(p::kLogPieceChars, 'a')).size() == 1);
    CHECK(Split(std::string(p::kLogPieceChars + 1, 'a')).size() == 2);
}

TEST_CASE("a long line is cut in pieces that fit, none dropped")
{
    // A line like the periodic one: figures separated by ", " and "; ", 5 000 bytes, with a tail that must survive.
    std::string line;
    for (int i = 0; line.size() < 5000; ++i) line += "draws " + std::to_string(i * 37) + (i % 5 == 4 ? "; " : ", ");
    line += "texels read through the callbacks: 12 reads";
    const auto pieces = Split(line);
    REQUIRE(pieces.size() > 4);
    for (const auto& piece : pieces) CHECK(piece.size() <= p::kLogPieceChars);
    CHECK(Joined(pieces) == line);
    CHECK(pieces.back().find("texels read through the callbacks: 12 reads") != std::string::npos);
}

TEST_CASE("a line with no separator is cut at the limit, never inside a UTF-8 sequence")
{
    std::string line;
    for (int i = 0; i < 1500; ++i) line += "\xC3\xA9";  // e acute, two bytes
    const auto pieces = Split(line);
    REQUIRE(pieces.size() >= 3);
    for (const auto& piece : pieces) CHECK(piece.size() <= p::kLogPieceChars);
    CHECK(Joined(pieces) == line);
    for (size_t i = 0; i + 1 < pieces.size(); ++i)
    {
        std::string_view body = pieces[i];
        body.remove_suffix(p::kMoreMark.size());
        if (i > 0) body.remove_prefix(p::kContMark.size());
        CHECK(body.size() % 2 == 0);  // whole sequences
    }
}

TEST_CASE("VFormat sizes its buffer to the text")
{
    CHECK(Formatted("%u reads, %.1f MiB", 12u, 3.5) == "12 reads, 3.5 MiB");
    const std::string longText(3000, 'x');
    const std::string out = Formatted("[%s] %d", longText.c_str(), 7);
    CHECK(out.size() == 3000 + 4);
    CHECK(out.substr(out.size() - 3) == "] 7");
    CHECK(p::FormatText("%s", longText.c_str()) == longText);
}

TEST_CASE("the timing sample is clamped and defaults to 8")
{
    CHECK(p::TimingSample() == p::kDefaultTimingSample);
    p::SetTimingSample(0);
    CHECK(p::TimingSample() == 1);
    p::SetTimingSample(1000);
    CHECK(p::TimingSample() == 64);
    p::SetTimingSample(16);
    CHECK(p::TimingSample() == 16);
    p::SetTimingSample(p::kDefaultTimingSample);
}
