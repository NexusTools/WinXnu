#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <variant>

namespace winxnu {

enum class ErrorCode : std::uint32_t {
    Ok = 0,
    InvalidArgument,
    NotFound,
    AlreadyExists,
    PermissionDenied,
    OutOfMemory,
    NotSupported,
    Timeout,
    IoError,
    ProtocolError,
    InternalError,
    OsError,
};

constexpr const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::NotFound: return "NotFound";
        case ErrorCode::AlreadyExists: return "AlreadyExists";
        case ErrorCode::PermissionDenied: return "PermissionDenied";
        case ErrorCode::OutOfMemory: return "OutOfMemory";
        case ErrorCode::NotSupported: return "NotSupported";
        case ErrorCode::Timeout: return "Timeout";
        case ErrorCode::IoError: return "IoError";
        case ErrorCode::ProtocolError: return "ProtocolError";
        case ErrorCode::InternalError: return "InternalError";
        case ErrorCode::OsError: return "OsError";
    }
    return "Unknown";
}

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::uint32_t os_error = 0;
    std::string message;

    [[nodiscard]] constexpr bool ok() const noexcept {
        return code == ErrorCode::Ok;
    }

    [[nodiscard]] explicit constexpr operator bool() const noexcept {
        return ok();
    }

    [[nodiscard]] static Status Ok() noexcept {
        return Status{};
    }

    [[nodiscard]] static Status Error(ErrorCode c, std::string msg = {}, std::uint32_t os_err = 0) {
        return Status{c, os_err, std::move(msg)};
    }
};

template <typename T>
class Result {
public:
    Result(const T& value) : storage_(value) {}
    Result(T&& value) noexcept(std::is_nothrow_move_constructible_v<T>)
        : storage_(std::move(value)) {}
    Result(const Status& status) : storage_(status) {}
    Result(Status&& status) noexcept : storage_(std::move(status)) {}

    [[nodiscard]] bool ok() const noexcept {
        return std::holds_alternative<T>(storage_);
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return ok();
    }

    [[nodiscard]] T& value() & noexcept {
        return std::get<T>(storage_);
    }

    [[nodiscard]] const T& value() const& noexcept {
        return std::get<T>(storage_);
    }

    [[nodiscard]] T&& value() && noexcept {
        return std::get<T>(std::move(storage_));
    }

    [[nodiscard]] const Status& status() const& noexcept {
        return std::get<Status>(storage_);
    }

    [[nodiscard]] Status status() && noexcept {
        return std::get<Status>(std::move(storage_));
    }

    [[nodiscard]] T* operator->() noexcept {
        return &std::get<T>(storage_);
    }

    [[nodiscard]] const T* operator->() const noexcept {
        return &std::get<T>(storage_);
    }

    [[nodiscard]] T& operator*() & noexcept {
        return std::get<T>(storage_);
    }

    [[nodiscard]] const T& operator*() const& noexcept {
        return std::get<T>(storage_);
    }

private:
    std::variant<T, Status> storage_;
};

} // namespace winxnu
