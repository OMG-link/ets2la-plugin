#include "game_pipe_sender.hpp"

#include <cstring>
#include <system_error>
#include <vector>

namespace link_ets2_nav {
namespace {

[[noreturn]] void fail(const char* operation, DWORD error)
{
    throw std::system_error(static_cast<int>(error), std::system_category(), operation);
}

bool client_gone(DWORD error)
{
    return error == ERROR_NO_DATA || error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED;
}

}

GamePipeSender::GamePipeSender(const wchar_t* name)
    : pipe_(CreateNamedPipeW(name, PIPE_ACCESS_OUTBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
          PIPE_TYPE_MESSAGE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
          static_cast<DWORD>(max_message_size), 0, 0, nullptr))
{
    if (pipe_ == INVALID_HANDLE_VALUE)
        fail("CreateNamedPipeW", GetLastError());
}

GamePipeSender::~GamePipeSender()
{
    DisconnectNamedPipe(pipe_);
    CloseHandle(pipe_);
}

GamePipeSender::Connection GamePipeSender::poll_connection()
{
    if (ConnectNamedPipe(pipe_, nullptr))
        return Connection::listening;

    const auto error = GetLastError();
    if (error == ERROR_PIPE_LISTENING)
        return Connection::listening;
    if (error == ERROR_PIPE_CONNECTED) {
        if (connected_)
            return Connection::connected;
        connected_ = true;
        return Connection::new_connection;
    }
    if (client_gone(error)) {
        listen();
        return Connection::listening;
    }
    fail("ConnectNamedPipe", error);
}

GamePipeSender::SendResult GamePipeSender::send(const std::uint8_t* payload, std::size_t size)
{
    return send(0, payload, size);
}

GamePipeSender::SendResult GamePipeSender::send(std::uint8_t type, const std::uint8_t* payload, std::size_t size)
{
    constexpr std::size_t header_size = 2;
    if (size > max_message_size - header_size)
        return SendResult::too_large;
    if (!connected_)
        return SendResult::offline;

    std::vector<std::uint8_t> message(header_size + size);
    message[0] = 3;
    message[1] = type;
    if (size != 0)
        std::memcpy(message.data() + header_size, payload, size);

    DWORD written = 0;
    const auto length = static_cast<DWORD>(message.size());
    if (WriteFile(pipe_, message.data(), length, &written, nullptr)) {
        if (written == length)
            return SendResult::written;
        // PIPE_NOWAIT message writes report success with zero bytes when quota is exhausted.
    }
    else {
        const auto error = GetLastError();
        if (!client_gone(error))
            fail("WriteFile", error);
    }

    listen();
    return SendResult::disconnected;
}

void GamePipeSender::listen()
{
    connected_ = false;
    if (!DisconnectNamedPipe(pipe_)) {
        const auto error = GetLastError();
        if (!client_gone(error))
            fail("DisconnectNamedPipe", error);
    }
    // The first nonblocking connect after disconnect only makes the instance available.
    if (!ConnectNamedPipe(pipe_, nullptr)) {
        const auto error = GetLastError();
        if (error != ERROR_PIPE_LISTENING && error != ERROR_PIPE_CONNECTED)
            fail("ConnectNamedPipe", error);
    }
}

}
