// Installs the zlib sectors' inflater (wxl/host/assets/Inflate.hpp) into StormLib.

#pragma once

namespace wxl::host::assets::internal {

    /// Puts the inflater in StormLib's place, once per process; called before an archive is opened.
    void InstallInflater();

} // namespace wxl::host::assets::internal
