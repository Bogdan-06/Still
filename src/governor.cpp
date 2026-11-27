#include "browser.hpp"
#include <algorithm>
#include <array>
#include <cwctype>
#include <chrono>

namespace still {
namespace {
constexpr UINT_PTR PolicyTimer = 2, ReclaimTimer = 4;
using namespace std::chrono_literals;
thread_local HWND game_watch_window{};
struct IdleLimits {
    std::chrono::seconds sleep, unload;
};
IdleLimits limits(bool gaming, const Preferences& prefs) {
    constexpr std::array<IdleLimits, 3> gaming_limits{{{10s, 90s}, {3s, 12s}, {1s, 5s}}};
    if (gaming) return gaming_limits[static_cast<std::size_t>(prefs.gaming_level)];
    auto idle = std::chrono::minutes(prefs.sleep_minutes);
    return {idle, idle * 4};
}
bool game_matches(std::wstring_view list, std::wstring_view exe) {
    while (!list.empty()) {
        const auto comma = list.find(L',');
        auto name = list.substr(0, comma);
        while (!name.empty() && iswspace(name.front())) name.remove_prefix(1);
        while (!name.empty() && iswspace(name.back())) name.remove_suffix(1);
        if (!name.empty() && CompareStringOrdinal(name.data(), static_cast<int>(name.size()),
            exe.data(), static_cast<int>(exe.size()), TRUE) == CSTR_EQUAL) return true;
        if (comma == std::wstring_view::npos) break;
        list.remove_prefix(comma + 1);
    }
    return false;
}
}

void Browser::watch_games() {
    const bool enabled = !closing_ && !prefs_.game_executables.empty();
    if (enabled && !game_hook_) {
        game_watch_window = window_;
        game_hook_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
            [](HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {
                if (game_watch_window) PostMessageW(game_watch_window, game_focus_message, 0, 0);
            }, 0, 0, WINEVENT_OUTOFCONTEXT);
        if (!game_hook_) game_watch_window = nullptr;
    } else if (!enabled && game_hook_) {
        UnhookWinEvent(std::exchange(game_hook_, nullptr));
        game_watch_window = nullptr;
    }
    if (!closing_) game_focus_changed();
}
void Browser::game_focus_changed() {
    if (closing_) return;
    detected_game_ = false;
    DWORD pid{};
    if (game_hook_) GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (pid && pid != GetCurrentProcessId()) {
        std::unique_ptr<void, decltype(&CloseHandle)> process(
            OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), CloseHandle);
        wchar_t path[32768];
        DWORD size = static_cast<DWORD>(std::size(path));
        if (process && QueryFullProcessImageNameW(process.get(), 0, path, &size)) {
            const auto full_path = std::wstring_view(path, size);
            const auto separator = full_path.find_last_of(L"\\/");
            detected_game_ = game_matches(prefs_.game_executables, full_path.substr(separator + 1));
        }
    }
    update_gaming();
}
void Browser::update_gaming() {
    const bool next = manual_gaming_ || detected_game_;
    if (next == gaming_) return;
    gaming_ = next;
    if (!gaming_) {
        const auto now = Clock::now();
        for (auto& item : tabs_) {
            item.background_since = now;
            if (item.sleep_pending || item.state == ResourceState::Suspended) resume(item);
        }
    }
    manage_timer();
    if (gaming_) release_inactive(false);
    schedule_views();
    status(gaming_ ? L"Gaming Mode on" : L"Gaming Mode off");
}
bool Browser::policy_candidate(const Tab& item) const {
    return item.key.id != active_id_ && item.controller && !item.loading && !item.failed &&
        !item.keep_awake && !item.protected_document && !item.popup && item.guard_ready &&
        (item.state == ResourceState::Active || item.state == ResourceState::Suspended) &&
        !tab_downloading(item.key.id);
}
void Browser::watch_pressure(bool enabled) {
    if (!enabled) {
        if (pressure_wait_) {
            SetThreadpoolWait(pressure_wait_, nullptr, nullptr);
            WaitForThreadpoolWaitCallbacks(pressure_wait_, TRUE);
            CloseThreadpoolWait(pressure_wait_);
            pressure_wait_ = nullptr;
        }
        low_memory_.reset();
        high_memory_.reset();
        checking_pressure_ = pressure_low_ = false;
        return;
    }
    if (checking_pressure_) return;
    checking_pressure_ = true;
    low_memory_.reset(CreateMemoryResourceNotification(LowMemoryResourceNotification));
    high_memory_.reset(CreateMemoryResourceNotification(HighMemoryResourceNotification));
    if (!low_memory_ || !high_memory_) return;
    pressure_wait_ = CreateThreadpoolWait([](PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT) {
        PostMessageW(static_cast<HWND>(context), pressure_message, 0, 0);
    }, window_, nullptr);
    if (pressure_wait_) SetThreadpoolWait(pressure_wait_, low_memory_.get(), nullptr);
}
void Browser::pressure_changed() {
    if (!pressure_wait_ || closing_) return;
    BOOL low{};
    if (!QueryMemoryResourceNotification(low_memory_.get(), &low)) return;
    pressure_low_ = low != FALSE;
    SetThreadpoolWait(pressure_wait_, pressure_low_ ? high_memory_.get() : low_memory_.get(), nullptr);
    if (pressure_low_) release_inactive(false);
    else schedule_views();
    manage_timer();
}
void Browser::manage_timer() {
    if (closing_) return;
    const auto now = Clock::now();
    const auto timing = limits(gaming_, prefs_);
    auto next = Clock::time_point::max();
    bool eligible = false;
    for (auto& item : tabs_) {
        if (!policy_candidate(item)) continue;
        eligible = true;
        const auto age = item.state == ResourceState::Suspended ? timing.unload : timing.sleep;
        if (age > 0s && !item.sleep_pending && !item.probe_pending)
            next = std::min(next, std::max(item.next_probe, item.background_since + age));
    }
    const bool queued_while_low = pressure_low_ && std::any_of(tabs_.begin(), tabs_.end(),
        [](const Tab& item) { return item.state == ResourceState::Starting; });
    watch_pressure(eligible || queued_while_low);
    if (eligible && (pressure_low_ || budget_exceeded_))
        next = std::min(next, now + 1500ms);
    else if (eligible && prefs_.memory_mib > 0)
        next = std::min(next, last_policy_ == Clock::time_point{} ? now + 30s : last_policy_ + 30s);
    if (next == Clock::time_point::max()) {
        if (std::exchange(policy_deadline_, {}) != Clock::time_point{}) KillTimer(window_, PolicyTimer);
        budget_exceeded_ = false;
        last_policy_ = {};
        return;
    }
    next = std::max(next, now + 250ms);
    if (policy_deadline_ != Clock::time_point{} &&
        next >= policy_deadline_ - 150ms && next <= policy_deadline_ + 150ms) return;
    const auto ms = std::chrono::ceil<std::chrono::milliseconds>(next - now).count();
    policy_deadline_ = SetTimer(window_, PolicyTimer, static_cast<UINT>(ms), nullptr) ? next : Clock::time_point{};
}
void Browser::request_sample(Sampling kind) {
    if (closing_ || (sampling_ && kind != Sampling::Reclaimed)) return;
    if (sampling_) {
        SetTimer(window_, ReclaimTimer, 600, nullptr);
        return;
    }
    sampling_ = true;
    struct Work {
        std::shared_ptr<MetricMailbox> mailbox;
        std::vector<DWORD> ids;
        Sampling kind;
    };
    auto work = std::make_unique<Work>(Work{mailbox_, process_ids(environment_), kind});
    auto submit = [](PTP_CALLBACK_INSTANCE, void* parameter) noexcept {
        std::unique_ptr<Work> work(static_cast<Work*>(parameter));
        auto& mailbox = *work->mailbox;
        try {
            auto sample = sample_processes(std::move(work->ids));
            std::lock_guard lock(mailbox.mutex);
            if (!mailbox.window) return;
            mailbox.result.emplace(work->kind, std::move(sample));
            PostMessageW(mailbox.window, metric_message, 0, 0);
        } catch (...) {
            std::lock_guard lock(mailbox.mutex);
            if (mailbox.window) PostMessageW(mailbox.window, metric_message, 0, 0);
        }
    };
    if (TrySubmitThreadpoolCallback(submit, work.get(), nullptr)) {
        // The callback owns the request as soon as submission succeeds.
        work.release();
    } else sampling_ = false;
}
void Browser::accept_sample() {
    sampling_ = false;
    std::optional<std::pair<Sampling, ProcessSample>> result;
    {
        std::lock_guard lock(mailbox_->mutex);
        result = std::exchange(mailbox_->result, {});
    }
    if (!result || closing_) return;
    const auto& [kind, sample] = *result;
    if (kind == Sampling::Policy) govern(sample);
    if (kind == Sampling::Reclaimed && reclaim_base_) {
        if (!sample.missed && !sample.processes.empty()) {
            reclaimed_ = int64_t(reclaim_base_) - int64_t(sample.private_commit);
        } else reclaimed_.reset();
        reclaim_base_ = 0;
    }
    if (panel_ == Panel::Performance) {
        cpu_ = sample.cpu(last_sample_);
        last_sample_ = sample;
        refresh();
    }
}
bool Browser::can_manage(Tab& item) {
    if (!policy_candidate(item)) return false;
    auto version = item.view.as<ICoreWebView2_8>();
    BOOL playing{};
    return version && SUCCEEDED(version->get_IsDocumentPlayingAudio(&playing)) && !playing;
}
void Browser::try_sleep(Tab& item) {
    if (item.probe_pending || item.sleep_pending || item.state != ResourceState::Active) return;
    auto webview = item.view.as<ICoreWebView2_3>();
    if (!webview) return;
    item.probe_pending = true;
    auto key = item.key;
    const auto navigation = item.navigation;
    auto check = callback<ICoreWebView2ExecuteScriptCompletedHandler>(
        [this, weak = guard(), key, navigation, gaming = gaming_](HRESULT result, LPCWSTR json) {
            if (!live(weak)) return;
            auto* item = tab(key);
            if (!item || item->navigation != navigation) return;
            item->probe_pending = false;
            if (gaming && !gaming_) {
                manage_timer();
                return;
            }
            if (FAILED(result) || !json || std::wstring_view(json) != L"true" || !can_manage(*item)) {
                item->next_probe = Clock::now() + 15s;
                manage_timer();
                return;
            }
            auto suspend = item->view.as<ICoreWebView2_3>();
            if (!suspend) return;
            item->sleep_pending = true;
            auto suspended = callback<ICoreWebView2TrySuspendCompletedHandler>(
                [this, weak, key, navigation](HRESULT status, BOOL success) {
                    if (!live(weak)) return;
                    auto* item = tab(key);
                    if (!item) return;
                    const bool pending = std::exchange(item->sleep_pending, false);
                    if (SUCCEEDED(status) && success && pending && item->navigation == navigation && can_manage(*item))
                        item->state = ResourceState::Suspended;
                    else {
                        resume(*item);
                        item->next_probe = Clock::now() + 15s;
                    }
                    refresh();
                    manage_timer();
                });
            if (FAILED(suspend->TrySuspend(suspended.get()))) {
                resume(*item);
                item->next_probe = Clock::now() + 15s;
                manage_timer();
            }
        });
    if (FAILED(item.view->ExecuteScript(L"typeof __stillMaySleep === 'function' && __stillMaySleep()", check.get()))) {
        item.probe_pending = false;
        item.next_probe = Clock::now() + 15s;
    }
}
void Browser::resume(Tab& item) {
    if (auto version = item.view.as<ICoreWebView2_3>()) version->Resume();
    item.sleep_pending = false;
    if (item.state == ResourceState::Suspended) item.state = ResourceState::Active;
}
void Browser::govern(const ProcessSample& sample) {
    BOOL low{};
    const bool pressure = low_memory_ && QueryMemoryResourceNotification(low_memory_.get(), &low) && low;
    const auto target = uint64_t(prefs_.memory_mib) * 1048576;
    const auto threshold = budget_exceeded_ ? target * 90 / 100 : target;
    budget_exceeded_ = target > 0 && (sample.private_commit > threshold || (sample.missed && budget_exceeded_));
    const bool manual = release_passes_ > 0;
    const bool urgent = pressure || budget_exceeded_ || manual;
    const auto now = Clock::now();
    last_policy_ = now;
    const auto timing = limits(gaming_, prefs_);
    std::vector<Tab*> candidates;
    for (auto& item : tabs_)
        if (policy_candidate(item)) candidates.push_back(&item);
    std::stable_sort(candidates.begin(), candidates.end(), [](const Tab* a, const Tab* b) {
        return a->background_since < b->background_since;
    });
    size_t unloaded{};
    size_t actions{};
    const auto limit = (manual || !urgent) ? candidates.size() : (pressure ? 8u : 4u);
    for (auto* candidate : candidates) {
        if (actions == limit) break;
        auto& item = *candidate;
        if (item.next_probe > now || item.probe_pending || item.sleep_pending) continue;
        const auto age = now - item.background_since;
        const bool sleep = urgent || (timing.sleep > 0s && age >= timing.sleep);
        const bool unload = urgent || (timing.unload > 0s && age >= timing.unload);
        if (!sleep || !can_manage(item)) continue;
        if (unload && item.state == ResourceState::Suspended) {
            close_view(item);
            ++unloaded;
            ++actions;
        } else if (item.state == ResourceState::Active) {
            try_sleep(item);
            ++actions;
        }
    }
    if (unloaded) {
        if (!reclaim_base_) {
            if (!sample.missed) reclaim_base_ = sample.private_commit;
            reclaimed_tabs_ = unloaded;
            reclaimed_.reset();
        } else {
            reclaimed_tabs_ += unloaded;
        }
        if (reclaim_base_) SetTimer(window_, ReclaimTimer, 3600, nullptr);
        refresh();
    }
    if (manual && --release_passes_ > 0) SetTimer(window_, 6, 1500, nullptr);
    manage_timer();
}
void Browser::release_inactive(bool manual) {
    if (manual) {
        release_passes_ = 2;
        status(L"Checking eligible inactive tabs");
    }
    if (sampling_) SetTimer(window_, 6, 500, nullptr);
    else request_sample(Sampling::Policy);
}
} // namespace still
