// SPDX-License-Identifier: GPL-3.0-or-later
// What the sample x64 host plugin (SampleHostPlugin.cpp) and the plugin test (HostPluginTest.cpp) agree on: opcodes,
// names, the fixture files and the reply structs of the plugin's synchronous calls.

#pragma once

#include <cstdint>

namespace sample
{
    constexpr uint16_t kMsgPing            = 900;
    constexpr uint16_t kMsgPong            = 901;
    constexpr uint16_t kCallLeaseEcho      = 902;
    constexpr uint16_t kCallQueryState     = 903;
    constexpr uint16_t kCallFilesCheck     = 904;
    constexpr uint16_t kCallSchedulerCheck = 905;
    constexpr uint16_t kCallSettingsQuery  = 906;
    constexpr uint16_t kCallStampQuery     = 907;

    constexpr uint32_t kServiceMagic = 0x57584C31u;

    /// The protocol version the plugin declares (WXL_HostPluginDesc::protocolVersion).
    constexpr uint32_t kProtocolVersion = 7;

    /// The plugin's declared name, and the channel it opens with its x86 side (the test).
    constexpr const char* kPluginName   = "sample-plugin";
    constexpr const char* kChannel      = "ring";
    constexpr uint64_t    kChannelBytes = 4096;

    /// Words of the channel's section (uint32_t index): the plugin writes the magic when it starts; the other side writes a
    /// value and signals the plugin's event; the plugin's thread answers with the complement and signals the other event;
    /// the plugin writes the stop mark in OnStop.
    constexpr uint32_t kRingMagicWord = 0;
    constexpr uint32_t kRingValueWord = 2;
    constexpr uint32_t kRingEchoWord  = 3;
    constexpr uint32_t kRingStopWord  = 4;
    constexpr uint32_t kRingMagic     = 0x52494E47u;
    constexpr uint32_t kStopJoined    = 0xD0D0u;  ///< the dedicated thread had ended when OnStop ran
    constexpr uint32_t kStopNotJoined = 0xBAD0u;  ///< it was still running

    /// Fixture files of a patch folder the test makes (the paths as a plugin names them).
    constexpr const char* kFixtureA        = "Shaders\\Pixel\\wxltest_a.bls";
    constexpr const char* kFixtureB        = "Shaders\\Pixel\\wxltest_b.txt";
    constexpr const char* kFixtureC        = "Shaders\\Vertex\\wxltest_c.bls";
    constexpr const char* kFixtureMissing  = "Shaders\\Pixel\\wxltest_missing.bls";
    constexpr const char* kFixtureAListed  = "shaders\\pixel\\wxltest_a.bls";
    constexpr uint32_t    kFixtureASize    = 300;

    /// Byte i of fixture A.
    constexpr uint8_t FixtureByte(uint32_t i)
    {
        return static_cast<uint8_t>((i * 7u + 3u) & 0xFFu);
    }

    struct LeaseReplyHeader
    {
        uint32_t magic;
        uint32_t byteCount;
        uint32_t xorSeed;
        uint32_t reserved;
    };

    struct StateReply
    {
        uint32_t startedCount;
        uint32_t lastFrame;
        uint32_t hasScheduler;
        uint32_t hasFiles;
        uint32_t serviceRoundTripOk;
        uint32_t badVersionNullOk;
        uint32_t oldVersionsNullOk;  ///< version 1 of the files and scheduler services is gone
        uint32_t chainReady;         ///< IsChainReady now
        uint32_t chainReadyCalls;    ///< times the callback registered in OnStart ran
        uint32_t channelCreated;     ///< the plugin created its channel (the other side had not)
        uint32_t threadWakes;        ///< times the dedicated thread woke for a value
        uint32_t echoValue;          ///< the last value it read
    };

    struct FilesReply
    {
        uint32_t chainReady;
        uint32_t lateRegistered;      ///< OnChainReady returned 1
        uint32_t lateCalledAtOnce;    ///< that callback had run when OnChainReady returned
        uint32_t sizeOk;              ///< GetFileSize of fixture A
        uint32_t fullReadOk;          ///< ReadFile of fixture A, bytes checked
        uint32_t tooSmallReportsSize; ///< ReadFile into a small buffer fails and reports the size
        uint32_t rangeOk;             ///< ReadRange [100, 150)
        uint32_t rangeClampedBytes;   ///< ReadRange of [290, 340): the bytes written (10 expected)
        uint32_t rangeAtEndOk;        ///< ReadRange at the end: succeeds with 0 bytes
        uint32_t rangePastEndFails;   ///< ReadRange beyond the end fails
        uint32_t missingFails;        ///< ReadRange of a missing file fails
        uint32_t looseOk;             ///< GetLoose: path, size and write time
        uint32_t looseStampOnlyOk;    ///< GetLoose with a stamp and no path
        uint32_t looseTooSmallFails;  ///< GetLoose into a buffer that cannot hold the path
        uint32_t looseMissingFails;
        uint32_t listCount;           ///< List("shaders\\", ".bls")
        uint32_t listFirstOk;         ///< sorted: fixture A first
        uint32_t listNoDotCount;      ///< List("Shaders/", "BLS")
        uint32_t listPrefixCount;     ///< List("shaders\\pixel", no extension)
        uint32_t listStopCount;       ///< a callback that stops after the first path
        uint32_t listNoneCount;       ///< List("shaders\\", ".nope")
        uint32_t listNullFails;       ///< no callback: WXL_HOST_FILES_LIST_FAILED
    };

    struct StampReply
    {
        uint32_t ok;
        uint32_t reserved;
        uint64_t size;
        uint64_t writeTime;
    };

    struct SchedulerReply
    {
        uint32_t workers;
        uint32_t threadCount;
        uint32_t submitOk;
        uint32_t itemsDone;
        uint32_t badIndex;
        uint32_t zeroSizeNull;
        uint32_t nullFnNull;
        uint32_t pollOk;
        uint32_t duplicateRefused;
        uint32_t explicitStopOk;      ///< StopThread joined: the body had ended when it returned
        uint32_t wakeCalled;          ///< StopThread called the thread's RequestStop
        uint32_t threadSubmitOk;      ///< the dedicated thread submitted and waited on a task set itself
    };

    struct SettingsReply
    {
        uint32_t settingsUpdates;  ///< OnSettings calls
        uint32_t greetingLen;      ///< GetSetting("greeting") as read at the last settings change
        uint32_t number;           ///< "number" parsed, 0xFFFFFFFF when absent
        uint32_t emptyLen;         ///< GetSetting("empty"): 0 for a key with an empty value
        uint32_t bigLen;           ///< length of "big", asked with a null buffer
        uint32_t missingAbsent;    ///< an unset key gives WXL_HOST_SETTING_ABSENT
        uint32_t truncLen;         ///< GetSetting("greeting") into 4 bytes: the full length
        uint32_t entryGreetingOk;  ///< "greeting" was readable in the entry point
        char     greeting[64];
        char     trunc[8];
    };
}
