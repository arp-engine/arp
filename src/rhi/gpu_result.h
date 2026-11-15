#pragma once

#include "core/diagnostics/diagnostic_error.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

namespace arp::rhi {

enum class DiagnosticContextField {
    RequestedBytes,
    AvailableBytes,
    ResourceIdentity,
    DeviceGeneration
};

struct DiagnosticContextValue {
    DiagnosticContextField field;
    std::uint64_t value;
};

// OperationResult/1: owned diagnostic identity and bounded scalar context.
// No truncation, borrowed string lifetime, allocation, logging or global error.
class Status final {
public:
    static constexpr std::size_t maxDiagnosticIdBytes = 192u;
    static constexpr std::size_t maxContextValues = 4u;

    static Status success() noexcept { return {}; }

    static Status failure(
        const char* diagnosticId, std::initializer_list<DiagnosticContextValue> context = {})
    {
        if (!diagnosticId)
            throw core::DiagnosticError("RHI-RESULT-DIAGNOSTIC-ID-CONTRACT");
        return failure(std::string_view(diagnosticId), context);
    }

    static Status failure(
        std::string_view diagnosticId, std::initializer_list<DiagnosticContextValue> context = {})
    {
        if (diagnosticId.empty() || diagnosticId.size() >= maxDiagnosticIdBytes
            || diagnosticId.find('\0') != std::string_view::npos)
            throw core::DiagnosticError("RHI-RESULT-DIAGNOSTIC-ID-CONTRACT");
        if (context.size() > maxContextValues)
            throw core::DiagnosticError("RHI-RESULT-CONTEXT-CAPACITY");
        Status result;
        std::memcpy(result.diagnosticId_.data(), diagnosticId.data(), diagnosticId.size());
        for (const auto& value : context)
            result.context_[result.contextCount_++] = value;
        return result;
    }

    bool ok() const noexcept { return diagnosticId_[0] == '\0'; }

    explicit operator bool() const noexcept { return ok(); }

    const char* diagnosticId() const noexcept { return ok() ? nullptr : diagnosticId_.data(); }

    std::string_view diagnosticIdView() const noexcept { return diagnosticId_.data(); }

    std::size_t contextCount() const noexcept { return contextCount_; }

    const DiagnosticContextValue* context() const noexcept { return context_.data(); }

    // Explicit cold exception boundary. Successful observation allocates nothing.
    void requireSuccess() const
    {
        if (!ok())
            throw core::DiagnosticError(diagnosticId());
    }

private:
    std::array<char, maxDiagnosticIdBytes> diagnosticId_{};
    std::array<DiagnosticContextValue, maxContextValues> context_{};
    std::size_t contextCount_ = 0u;
};

// Recoverable operation result. Extraction consumes custody, including when the
// value itself is an owned object; neither failure nor a moved result has value.
template <class T> class Result final {
    static_assert(std::is_nothrow_move_constructible_v<T>);
    static_assert(std::is_nothrow_destructible_v<T>);

public:
    static Result success(T value) noexcept { return Result(std::move(value)); }

    static Result failure(Status status)
    {
        if (status.ok())
            throw core::DiagnosticError("RHI-RESULT-FAILURE-STATUS-REQUIRED");
        return Result(std::move(status), std::nullopt);
    }

    static Result failure(std::string_view diagnosticId)
    {
        return failure(Status::failure(diagnosticId));
    }

    static Result failure(const char* diagnosticId)
    {
        return failure(Status::failure(diagnosticId));
    }

    Result(const Result&) = delete;
    Result& operator=(const Result&) = delete;

    Result(Result&& other) noexcept : status_(other.status_), value_(std::move(other.value_))
    {
        other.consume();
    }

    Result& operator=(Result&& other) noexcept
    {
        if (this != &other) {
            value_.reset();
            status_ = other.status_;
            if (other.value_)
                value_.emplace(std::move(*other.value_));
            other.consume();
        }
        return *this;
    }

    bool ok() const noexcept { return status_.ok() && value_.has_value(); }

    explicit operator bool() const noexcept { return ok(); }

    const Status& status() const noexcept { return status_; }

    const T& value() const&
    {
        requireValue();
        return *value_;
    }

    const T& value() const&& = delete;

    T takeValue() &&
    {
        requireValue();
        T result(std::move(*value_));
        consume();
        return result;
    }

private:
    explicit Result(T value) noexcept : value_(std::move(value)) {}

    Result(Status status, std::nullopt_t) noexcept : status_(std::move(status)) {}

    void requireValue() const
    {
        if (!ok())
            throw core::DiagnosticError("RHI-RESULT-VALUE-UNAVAILABLE");
    }

    void consume() noexcept
    {
        value_.reset();
        // This constant always satisfies the fixed diagnostic contract.
        status_ = Status::failure("RHI-RESULT-CONSUMED");
    }

    Status status_;
    std::optional<T> value_;
};
} // namespace arp::rhi
