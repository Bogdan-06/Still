#include "browser.hpp"
#include <cwchar>
#include <thread>

namespace still {
namespace {
std::wstring extension_error(HRESULT result) {
    if (result == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || result == E_INVALIDARG)
        return L"WebView2 couldn’t read the extension’s manifest.json.";
    if (result == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED) || result == E_NOINTERFACE)
        return L"Extension support is unavailable in this WebView2 environment.";
    if (result == E_ACCESSDENIED) return L"WebView2 rejected a reserved file name in the extension.";
    wchar_t code[24]{};
    swprintf(code, std::size(code), L"0x%08lX", static_cast<unsigned long>(result));
    return std::wstring(L"WebView2 couldn’t complete the extension change (") + code + L").";
}
}

std::wstring Browser::selected_store_id() const {
    return launch_.private_mode || tabs_.empty() ? std::wstring{} : chrome_store_id(tabs_[selected_index()].url);
}

bool Browser::store_bar_visible() const {
    return native_chrome_enabled_ && !fullscreen_ && !launch_.private_mode && panel_ == Panel::None &&
        !tabs_.empty() && !tabs_[selected_index()].failed && !selected_store_id().empty();
}

bool Browser::extensions_context_active() const {
    return panel_ == Panel::Extensions || (listing_install_ && store_bar_visible() &&
        store_extension_id_ == selected_store_id());
}

void Browser::install_listing_extension() {
    if (!store_bar_visible() || extensions_busy_ || extension_context_pending_) return;
    const auto id = selected_store_id();
    close_extensions();
    store_extension_id_ = id;
    listing_install_ = listing_install_requested_ = true;
    extension_status_ = L"Preparing the extension manager…";
    refresh_extensions();
}

void Browser::close_extensions() {
    ++extensions_generation_;
    KillTimer(window_, store_extension_timer);
    store_extension_job_ = {};
    listing_install_ = listing_install_requested_ = false;
    extensions_.clear();
    extension_profile_.reset();
    if (extension_controller_) extension_controller_->Close();
    extension_controller_.reset();
    extensions_busy_ = false;
    extension_context_pending_ = false;
    extension_status_.clear();
}

void Browser::refresh_extensions() {
    if (closing_ || launch_.private_mode || !extensions_context_active() ||
        extensions_busy_ || extension_context_pending_) return;
    if (!extension_profile_ && web_profile_) {
        extension_profile_ = web_profile_.as<ICoreWebView2Profile7>();
        if (!extension_profile_) { extension_status_ = extension_error(E_NOINTERFACE); refresh(); return; }
    }

    const auto generation = extensions_generation_;
    if (extension_profile_) {
        extensions_busy_ = true;
        auto done = callback<ICoreWebView2ProfileGetBrowserExtensionsCompletedHandler>(
            [this, weak = guard(), generation](HRESULT result, ICoreWebView2BrowserExtensionList* list) {
                if (!live(weak) || generation != extensions_generation_) return;
                extensions_busy_ = false;
                if (!extensions_context_active()) { close_extensions(); refresh(); return; }
                extensions_.clear();
                UINT32 count{};
                if (FAILED(result) || !list || FAILED(list->get_Count(&count))) {
                    extension_status_ = FAILED(result) ? extension_error(result) : L"Couldn’t read installed extensions.";
                } else {
                    for (UINT32 i = 0; i < count; ++i) {
                        Com<ICoreWebView2BrowserExtension> handle;
                        if (FAILED(list->GetValueAtIndex(i, handle.put())) || !handle) continue;
                        LPWSTR raw_id{}, raw_name{};
                        BOOL enabled{};
                        handle->get_Id(&raw_id);
                        handle->get_Name(&raw_name);
                        handle->get_IsEnabled(&enabled);
                        extensions_.push_back({std::move(handle), take(raw_name), take(raw_id), enabled != FALSE});
                    }
                    if (std::exchange(listing_install_requested_, false)) {
                        post([this, generation] {
                            if (generation == extensions_generation_ && extensions_context_active()) install_store_extension();
                        });
                    }
                }
                listing_install_requested_ = false;
                refresh();
            });
        const auto result = extension_profile_->GetBrowserExtensions(done.get());
        if (FAILED(result)) {
            extensions_busy_ = false;
            extension_status_ = extension_error(result);
        }
        refresh();
        return;
    }

    if (!environment_) {
        if (!engine_failed_) initialize_engine();
        return;
    }

    // WebView2 exposes its profile through a controller. The manager only needs
    // this hidden controller when no browsing tab has opened the engine yet.
    extension_context_pending_ = true;
    auto ready = callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
        [this, weak = guard(), generation](HRESULT result, ICoreWebView2Controller* controller) {
            if (!live(weak) || generation != extensions_generation_ || !extensions_context_active()) {
                if (controller) controller->Close();
                return;
            }
            extension_context_pending_ = false;
            if (SUCCEEDED(result) && controller) {
                controller->put_IsVisible(FALSE);
                Com<ICoreWebView2> view;
                Com<ICoreWebView2Profile> profile;
                if (SUCCEEDED(controller->get_CoreWebView2(view.put())) && view) {
                    if (auto advanced = view.as<ICoreWebView2_13>())
                        advanced->get_Profile(profile.put());
                }
                extension_profile_ = profile.as<ICoreWebView2Profile7>();
                if (extension_profile_) {
                    extension_controller_ = Com(controller);
                    refresh_extensions();
                    return;
                }
                controller->Close();
            }
            extension_status_ = FAILED(result) ? extension_error(result) : extension_error(E_NOINTERFACE);
            refresh();
        });
    const auto result = environment_->CreateCoreWebView2Controller(window_, ready.get());
    if (FAILED(result)) {
        extension_context_pending_ = false;
        extension_status_ = extension_error(result);
        refresh();
    }
}

void Browser::finish_extension_change(HRESULT result, std::wstring success) {
    extensions_busy_ = false;
    if (closing_ || !extensions_context_active()) { close_extensions(); refresh(); return; }
    extension_status_ = SUCCEEDED(result) ? std::move(success) : extension_error(result);
    refresh_extensions();
}

void Browser::load_extension() {
    if (launch_.private_mode || panel_ != Panel::Extensions || !extension_profile_ || extensions_busy_) return;
    const auto generation = extensions_generation_;
    extensions_busy_ = true;
    auto folder = pick_local_path(true);
    if (closing_ || generation != extensions_generation_) return;
    if (!folder || panel_ != Panel::Extensions) { finish_extension_change(S_OK, {}); return; }
    std::error_code error;
    if (!fs::is_regular_file(*folder / L"manifest.json", error)) {
        finish_extension_change(HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND), {});
        return;
    }
    const auto message = L"Load this extension? Extensions can read and change sites according to their permissions.\n\n"
        + folder->wstring();
    const bool accepted = confirm(L"Load unpacked extension", message, L"Load extension");
    if (closing_ || generation != extensions_generation_) return;
    if (!accepted || panel_ != Panel::Extensions) { finish_extension_change(S_OK, {}); return; }
    auto done = callback<ICoreWebView2ProfileAddBrowserExtensionCompletedHandler>(
        [this, weak = guard(), generation](HRESULT result, ICoreWebView2BrowserExtension*) {
            if (live(weak) && generation == extensions_generation_)
                finish_extension_change(result, L"Extension loaded. Reload tabs to apply it.");
        });
    const auto result = extension_profile_->AddBrowserExtension(folder->c_str(), done.get());
    if (FAILED(result)) finish_extension_change(result, {});
    else refresh();
}

void Browser::install_store_extension() {
    if (launch_.private_mode || !extensions_context_active() || !extension_profile_ ||
        extensions_busy_ || !valid_chrome_store_id(store_extension_id_)) return;
    if (std::any_of(extensions_.begin(), extensions_.end(), [this](const auto& extension) {
        return extension.id == store_extension_id_;
    })) {
        extension_status_ = L"This Chrome Web Store extension is already installed.";
        refresh();
        return;
    }
    if (!SetTimer(window_, store_extension_timer, 100, nullptr)) {
        extension_status_ = L"Couldn’t start the store download.";
        refresh();
        return;
    }
    extensions_busy_ = true;
    extension_status_ = L"Downloading and verifying the Chrome Web Store package…";
    try {
        std::promise<std::shared_ptr<StoreExtensionPackage>> promise;
        store_extension_job_ = promise.get_future();
        std::thread([promise = std::move(promise), root = launch_.directory / L"store-extensions",
            id = store_extension_id_, runtime = runtime_]() mutable {
            try {
                promise.set_value(prepare_chrome_store_extension(root, id, runtime));
            } catch (...) {
                promise.set_exception(std::current_exception());
            }
        }).detach();
    } catch (...) {
        KillTimer(window_, store_extension_timer);
        store_extension_job_ = {};
        extensions_busy_ = false;
        extension_status_ = L"Couldn’t start the store download.";
    }
    refresh();
}

void Browser::finish_store_download() {
    if (!store_extension_job_.valid() ||
        store_extension_job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready || prompt_open()) return;
    KillTimer(window_, store_extension_timer);
    if (closing_ || !extensions_context_active()) { close_extensions(); refresh(); return; }

    std::shared_ptr<StoreExtensionPackage> package;
    try {
        package = store_extension_job_.get();
    } catch (const StoreExtensionError& error) {
        extensions_busy_ = false;
        const auto message = std::string_view(error.what());
        extension_status_.assign(message.begin(), message.end());
        refresh();
        return;
    } catch (...) {
        extensions_busy_ = false;
        extension_status_ = L"Couldn’t read the extension package.";
        refresh();
        return;
    }
    const auto generation = extensions_generation_;
    const auto message = L"Install " + package->name + L" (" + package->version +
        L") from the Chrome Web Store?\n\nExtensions can read and change sites according to their permissions." +
        (package->permissions.empty() ? std::wstring{} : L"\n\nRequested permissions: " + package->permissions) +
        L"\n\nStore ID: " + store_extension_id_;
    const bool accepted = confirm(L"Install Chrome Web Store extension", message, L"Install");
    if (closing_ || generation != extensions_generation_) return;
    if (!accepted || !extensions_context_active()) { finish_extension_change(S_OK, {}); return; }
    extension_status_ = L"Installing in Still…";

    auto done = callback<ICoreWebView2ProfileAddBrowserExtensionCompletedHandler>(
        [this, weak = guard(), generation, package](HRESULT result, ICoreWebView2BrowserExtension*) {
            if (SUCCEEDED(result)) package->keep = true;
            if (live(weak) && generation == extensions_generation_)
                finish_extension_change(result, L"Extension installed. Reload tabs to apply it.");
        });
    const auto result = extension_profile_->AddBrowserExtension(package->folder.c_str(), done.get());
    if (FAILED(result)) finish_extension_change(result, {});
    else refresh();
}

void Browser::change_extension(size_t index, bool remove) {
    if (launch_.private_mode || panel_ != Panel::Extensions || !extension_profile_ ||
        extensions_busy_ || index >= extensions_.size()) return;
    const auto generation = extensions_generation_;
    const auto extension = extensions_[index];
    extensions_busy_ = true;
    if (remove) {
        const bool accepted = confirm(L"Remove extension?", L"Remove " + extension.name + L" from Still?", L"Remove");
        if (closing_ || generation != extensions_generation_) return;
        if (!accepted || panel_ != Panel::Extensions) { finish_extension_change(S_OK, {}); return; }
        auto done = callback<ICoreWebView2BrowserExtensionRemoveCompletedHandler>(
            [this, weak = guard(), generation, root = launch_.directory / L"store-extensions", id = extension.id](HRESULT result) {
                if (SUCCEEDED(result) && valid_chrome_store_id(id)) {
                    std::error_code error;
                    fs::remove_all(root / id, error);
                }
                if (live(weak) && generation == extensions_generation_)
                    finish_extension_change(result, L"Extension removed. Reload tabs to clear its changes.");
            });
        const auto result = extension.handle->Remove(done.get());
        if (FAILED(result)) finish_extension_change(result, {});
    } else {
        const bool enable = !extension.enabled;
        auto done = callback<ICoreWebView2BrowserExtensionEnableCompletedHandler>(
            [this, weak = guard(), generation, enable](HRESULT result) {
                if (live(weak) && generation == extensions_generation_)
                    finish_extension_change(result, enable ? L"Extension enabled. Reload tabs to apply it." :
                        L"Extension disabled. Reload tabs to clear its changes.");
            });
        const auto result = extension.handle->Enable(enable, done.get());
        if (FAILED(result)) finish_extension_change(result, {});
    }
    refresh();
}

std::vector<Row> Browser::extension_rows() const {
    std::vector<Row> rows;
    if (!extension_profile_) {
        if (!extension_status_.empty()) rows.push_back({extension_status_, L""});
        else if (engine_failed_) rows.push_back({L"WebView2 couldn’t start", L"Check the Evergreen WebView2 Runtime."});
        else rows.push_back({L"Opening extension manager…", L""});
        return rows;
    }
    if (!store_extension_id_.empty()) {
        rows.push_back({L"Install from Chrome Web Store", L"Download the extension from the open listing", L"Install",
            extensions_busy_ ? 0 : InstallStoreExtension});
    } else {
        rows.push_back({L"Chrome Web Store", L"Open a listing, then return here to install", L"Browse",
            extensions_busy_ ? 0 : BrowseExtensionStore});
    }
    rows.push_back({L"Load unpacked", L"Choose an extension folder containing manifest.json", L"Browse",
        extensions_busy_ ? 0 : LoadExtension});
    if (!extension_status_.empty()) rows.push_back({extension_status_, L""});
    if (extensions_.empty() && !extensions_busy_) rows.push_back({L"No extensions installed", L""});
    for (size_t i = 0; i < extensions_.size() && i < size_t(PanelSecondary - PanelRow); ++i) {
        const auto& extension = extensions_[i];
        rows.push_back({extension.name.empty() ? extension.id : extension.name,
            extension.enabled ? L"Enabled" : L"Disabled", extension.enabled ? L"Disable" : L"Enable",
            extensions_busy_ ? 0 : PanelRow + int(i), !extensions_busy_});
    }
    return rows;
}
}
