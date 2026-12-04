// Groups several WXL_SETTINGS structures of one extension into a single `WXL_SettingsApi::Declare` call
// while keeping each structure's section (`[Terminal]` and `[Files]` for wxl-host, `[Render]` and `[Gx]` for wxl-vulkan) in the
// `.ini`. Prevents the Lua bridge of `wxl-core` from registering only the first declared structure (1 key).
// Keys are looked up by name alone: the keys of the structures of one extension are distinct.

#pragma once

#include <wxl/Settings.hpp>

#include <cstring>
#include <iterator>
#include <string>
#include <tuple>
#include <vector>

namespace wxl::host::settings
{
    template <class... Structs>
    class MultiSettings
    {
    public:
        bool Start()
        {
            const auto started = TryStart();
            if (!started) wxl::Log::Warn("settings unavailable ({}): the defaults apply", started.Message());
            return started.HasValue();
        }

        wxl::Result<void> TryStart()
        {
            const WXL_SettingsApi* api = wxl::detail::SettingsService();
            if (!api) return wxl::Error::Unsupported;

            const std::tuple<Structs...> defaults{};
            std::vector<std::string>     texts;
            std::vector<WXL_SettingDecl> decls;
            texts.reserve(TotalCount());
            decls.reserve(TotalCount());

            std::apply(
                [&](const auto&... s) {
                    (CollectStruct(s, texts, decls), ...);
                },
                defaults);

            if (const int status = api->Declare(decls.data(), static_cast<uint32_t>(decls.size())))
                return static_cast<wxl::Error>(status);

            std::apply(
                [&](auto&... s) {
                    (ReadStruct(api, s), ...);
                },
                m_values);

            auto follow = wxl::SignalOf<wxl::SettingChanged>().Priority(wxl::priority::First - 1).Connect(
                [this](const wxl::events::SettingChangedArgs& e) {
                    if (!e.extension || std::strcmp(e.extension, wxl::ExtensionName()) != 0) return;
                    std::apply(
                        [&](auto&... s) {
                            (ApplyChange(e.key, e.value, s), ...);
                        },
                        m_values);
                });
            if (!follow) return follow.Code();
            m_follow = std::move(*follow);
            return {};
        }

        template <class S>
        const S& Get() const
        {
            return std::get<S>(m_values);
        }

        wxl::Signal<wxl::SettingChangedArgs> Changed() const
        {
            return wxl::SignalOf<wxl::SettingChanged>().Filter([](const wxl::events::SettingChangedArgs& e) {
                return e.extension && std::strcmp(e.extension, wxl::ExtensionName()) == 0;
            });
        }

    private:
        static constexpr size_t TotalCount()
        {
            return (std::size(wxl::SettingsTraits<Structs>::kInfos) + ...);
        }

        template <class S>
        static void CollectStruct(const S& s, std::vector<std::string>& texts, std::vector<WXL_SettingDecl>& decls)
        {
            using Traits = wxl::SettingsTraits<S>;
            Traits::Each(s, [&](const wxl::SettingInfo& info, const auto& field) {
                texts.push_back(wxl::detail::SettingText(field));
                WXL_SettingDecl d{};
                d.structSize = sizeof d;
                d.section    = Traits::kSection;
                d.key        = info.key;
                d.kind       = info.kind;
                d.value      = texts.back().c_str();
                d.doc        = info.doc;
                d.min        = info.min;
                d.max        = info.max;
                d.step       = info.step;
                d.ui         = info.ui;
                decls.push_back(d);
            });
        }

        template <class S>
        static void ReadStruct(const WXL_SettingsApi* api, S& s)
        {
            using Traits = wxl::SettingsTraits<S>;
            Traits::Each(s, [&](const wxl::SettingInfo& info, auto& field) {
                if (auto text = wxl::detail::SettingGet(api, info.key)) wxl::detail::SettingValue(*text, field);
            });
        }

        template <class S>
        static void ApplyChange(const char* key, const char* value, S& s)
        {
            using Traits = wxl::SettingsTraits<S>;
            Traits::Each(s, [&](const wxl::SettingInfo& info, auto& field) {
                if (std::strcmp(key, info.key) == 0) wxl::detail::SettingValue(std::string(value), field);
            });
        }

        std::tuple<Structs...> m_values{};
        wxl::Connection        m_follow;
    };
}
