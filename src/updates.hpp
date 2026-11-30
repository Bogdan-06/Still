#pragma once
#include "native.hpp"
#include <future>
#include <functional>
#include <optional>

namespace still {
enum class UpdateState { waiting, checking, current, available, downloading, ready, error };

struct UpdateRelease {
    std::wstring version, digest;
    size_t size{};
};

struct StagedUpdate {
    fs::path directory;
    bool handed_off{};
    ~StagedUpdate();
};

struct UpdateReply {
    std::optional<UpdateRelease> release;
    std::shared_ptr<StagedUpdate> staged;
    std::wstring error;
};

class Updates {
    fs::path file_, marker_;
    std::optional<UpdateRelease> release_;
    std::shared_ptr<StagedUpdate> staged_;
    std::future<UpdateReply> job_;
    UpdateState state_{UpdateState::waiting};
    std::wstring current_, error_;
    bool start(std::function<UpdateReply()> work, UpdateState running);
public:
    explicit Updates(const fs::path& profile);
    UpdateState state() const { return state_; }
    bool attention() const { return state_ == UpdateState::available || state_ == UpdateState::ready; }
    bool check(bool automatic);
    bool download();
    bool poll();
    bool restart(const fs::path& explicit_profile);
    std::wstring detail() const;
};

int apply_update(const std::vector<std::wstring>& arguments);
std::wstring finish_update(std::wstring_view job, std::wstring_view result);
}
