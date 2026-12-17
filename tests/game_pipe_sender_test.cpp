#include "game_pipe_sender.hpp"

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using link_ets2_nav::GamePipeSender;

namespace {

const char* result_name(GamePipeSender::SendResult result)
{
    switch (result) {
    case GamePipeSender::SendResult::written: return "written";
    case GamePipeSender::SendResult::offline: return "offline";
    case GamePipeSender::SendResult::disconnected: return "disconnected";
    case GamePipeSender::SendResult::too_large: return "too-large";
    }
    throw std::logic_error("Unexpected send result");
}

void send_bad_message(const std::wstring& name, const std::wstring& kind)
{
    std::vector<std::uint8_t> message{3, 0};
    if (kind == L"empty")
        message.resize(0);
    else if (kind == L"short")
        message.resize(1);
    else if (kind == L"version")
        message[0] = 2;
    else if (kind == L"type")
        message[1] = 1;
    else if (kind == L"oversize")
        message.resize(GamePipeSender::max_message_size + 1);
    else if (kind.rfind(L"raw-", 0) != 0)
        throw std::invalid_argument("Unknown malformed message");

    // This fixture deliberately bypasses the production sender's header and length checks.
    const auto pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_OUTBOUND,
        PIPE_TYPE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1,
        static_cast<DWORD>(2 * GamePipeSender::max_message_size), 0, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Could not create malformed-message pipe");

    std::cout << "ready" << std::endl;
    const auto connected = ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED;
    const auto write = [pipe](const std::vector<std::uint8_t>& bytes) {
        DWORD written = 0;
        const auto size = static_cast<DWORD>(bytes.size());
        return WriteFile(pipe, bytes.data(), size, &written, nullptr) && written == size;
    };
    auto sent = connected;
    if (kind.rfind(L"raw-", 0) == 0) {
        std::wistringstream sequence(kind.substr(4));
        for (std::wstring hex; std::getline(sequence, hex, L'_');) {
            message.clear();
            if (hex.size() % 2 != 0) throw std::invalid_argument("Invalid raw message");
            for (std::size_t i = 0; i < hex.size(); i += 2)
                message.push_back(static_cast<std::uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
            sent = sent && write(message);
        }
    } else {
        sent = sent && write(message);
    }
    if (sent) {
        std::cout << "written" << std::endl;
        std::string stop;
        std::getline(std::cin, stop);
    }
    CloseHandle(pipe);
    if (!sent)
        throw std::runtime_error("Could not send malformed message");
}

void serve(const std::wstring& name)
{
    GamePipeSender sender(name.c_str());
    std::cout << "ready" << std::endl;
    for (std::string line; std::getline(std::cin, line);) {
        // Windows PowerShell's redirected StreamWriter can prefix its first command with a UTF-8 BOM.
        if (line.compare(0, 3, "\xef\xbb\xbf") == 0)
            line.erase(0, 3);
        std::istringstream args(line);
        std::string command;
        args >> command;
        if (command == "stop")
            return;
        if (command == "connect") {
            while (sender.poll_connection() != GamePipeSender::Connection::new_connection)
                Sleep(1);
            std::cout << "connected" << std::endl;
        }
        else if (command == "fixed") {
            const std::uint8_t payload[]{0, 255};
            std::cout << result_name(sender.send(payload, sizeof(payload))) << std::endl;
        }
        else if (command == "pattern") {
            std::size_t size;
            unsigned seed;
            if (!(args >> size >> seed) || size > GamePipeSender::max_message_size)
                throw std::invalid_argument("Invalid pattern arguments");
            std::vector<std::uint8_t> payload(size);
            for (std::size_t i = 0; i < size; ++i)
                payload[i] = static_cast<std::uint8_t>(i + seed);
            std::cout << result_name(sender.send(payload.data(), payload.size())) << std::endl;
        }
        else if (command == "fill") {
            const std::vector<std::uint8_t> payload(GamePipeSender::max_message_size - 2, 0xfb);
            for (int count = 0; ; ++count) {
                const auto result = sender.send(payload.data(), payload.size());
                if (result == GamePipeSender::SendResult::disconnected) {
                    std::cout << "full " << count << std::endl;
                    break;
                }
                if (result != GamePipeSender::SendResult::written || count == 1023)
                    throw std::runtime_error("Expected the paused reader to exhaust pipe space");
            }
        }
        else {
            throw std::invalid_argument("Unknown sender command: " + command);
        }
    }
}

}

int wmain(int argc, wchar_t** argv)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    try {
        if (argc != 2 && argc != 3)
            throw std::invalid_argument("Expected a pipe name and an optional malformed message kind");
        const std::wstring name = LR"(\\.\pipe\)" + std::wstring(argv[1]);
        if (argc == 3)
            send_bad_message(name, argv[2]);
        else
            serve(name);
        return 0;
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
