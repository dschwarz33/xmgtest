#pragma once

#include <cstdint>

namespace ktc::gaming {
// Single owner: the gaming worker. Only refresh after a fresh confirmation of
// the game, profile, access point and user consent. Never log the account.
class ScanGuard final {
public:
    ScanGuard() = default;
    ScanGuard(const ScanGuard &) = delete;
    ScanGuard &operator=(const ScanGuard &) = delete;
    ~ScanGuard();

    // A live lease and an installed integration do not prove enforcement.
    [[nodiscard]] bool refresh() noexcept;
    void release() noexcept;

private:
    int fd_ = -1;
    std::int64_t slot_ = -1;
};
}
