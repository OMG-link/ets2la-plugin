#include "navigation_game_info.hpp"
#include "version.hpp"

#include <Windows.h>
#include <ShlObj.h>
#include <Shellapi.h>
#include <amtrucks/scssdk_ats.h>
#include <eurotrucks2/scssdk_eut2.h>
#include <filesystem>
#include <stdexcept>

namespace link_ets2_nav {
namespace {
namespace fs = std::filesystem;

std::string utf8(const fs::path& path)
{
    const auto encoded = path.u8string();
    return {encoded.begin(), encoded.end()};
}

fs::path executable_path()
{
    std::wstring buffer(512, L'\0');
    while (true) {
        const auto count = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (count == 0)
            throw std::runtime_error("Could not locate the running game executable");
        if (count < buffer.size()) {
            buffer.resize(count);
            return fs::canonical(fs::path(buffer));
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::string executable_version(const fs::path& path)
{
    DWORD ignored = 0;
    const auto size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    std::vector<std::uint8_t> data(size);
    if (size == 0 || !GetFileVersionInfoW(path.c_str(), 0, size, data.data()))
        throw std::runtime_error("Could not read the running game executable version");
    void* resource = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", &resource, &length) || length < sizeof(VS_FIXEDFILEINFO))
        throw std::runtime_error("The game executable has no fixed file version");
    const auto& version = *static_cast<const VS_FIXEDFILEINFO*>(resource);
    return std::to_string(HIWORD(version.dwFileVersionMS)) + "." +
        std::to_string(LOWORD(version.dwFileVersionMS)) + "." +
        std::to_string(HIWORD(version.dwFileVersionLS)) + "." +
        std::to_string(LOWORD(version.dwFileVersionLS));
}

fs::path user_directory(std::string_view game_id)
{
    const wchar_t* folder;
    if (game_id == SCS_GAME_ID_EUT2)
        folder = L"Euro Truck Simulator 2";
    else if (game_id == SCS_GAME_ID_ATS)
        folder = L"American Truck Simulator";
    else
        throw std::runtime_error("Could not resolve the SCS game user directory for this game ID");

    int argc = 0;
    std::unique_ptr<wchar_t*, decltype(&LocalFree)> args(CommandLineToArgvW(GetCommandLineW(), &argc), LocalFree);
    if (!args)
        throw std::runtime_error("Could not read game launch parameters");
    fs::path home;
    for (int i = 1; i < argc; ++i) {
        if (_wcsicmp(args.get()[i], L"-homedir") != 0)
            continue;
        if (++i >= argc || args.get()[i][0] == L'\0')
            throw std::runtime_error("The game -homedir option has no directory");
        home = args.get()[i];
    }
    if (home.empty()) {
        wchar_t* documents = nullptr;
        const auto result = SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &documents);
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owned(documents, CoTaskMemFree);
        if (FAILED(result))
            throw std::runtime_error("Could not locate the Windows Documents folder");
        home = documents;
    }

    // Resolve directory redirection and junctions without reading the game log.
    return fs::weakly_canonical(fs::absolute(home / folder / L"game.log.txt")).parent_path();
}

}

GameInfo read_game_info(const scs_telemetry_init_params_v101_t& sdk, scs_u32_t sdk_version)
{
    const auto executable = executable_path();
    const auto installation = executable.parent_path().parent_path().parent_path();
    return {sdk.common.game_id, executable_version(executable), utf8(executable), utf8(installation),
        utf8(user_directory(sdk.common.game_id)), ets2la_plugin::VERSION, sdk_version, sdk.common.game_version};
}

}
