#include "browser.hpp"
#include "chrome.hpp"
#include "prompt.hpp"
#include "policy.hpp"
#ifdef _MSC_VER
#include <WebView2EnvironmentOptions.h>
#endif
#include <algorithm>
#include <array>
#include <cwchar>

namespace still {
namespace {
struct PromptDeferral {
    Com<ICoreWebView2Deferral> value;
    ~PromptDeferral() { if (value) value->Complete(); }
};
template<class Event>
std::shared_ptr<PromptDeferral> defer_prompt(Event* event) {
    auto deferred = std::make_shared<PromptDeferral>();
    if (FAILED(event->GetDeferral(deferred->value.put())) || !deferred->value) return {};
    return deferred;
}
constexpr auto store_listing_click = LR"JS(
(() => {
  if (window !== window.top || location.origin !== "https://chromewebstore.google.com") return;
  const send = window.chrome?.webview?.postMessage.bind(window.chrome.webview);
  if (!send) return;

  window.addEventListener("click", event => {
    if (!event.isTrusted || event.button !== 0 ||
        !/^\/detail\/(?:[^/]+\/)?[a-p]{32}\/?$/.test(location.pathname)) return;
    const button = event.composedPath().find(node => node instanceof HTMLButtonElement);
    if (!button || button.disabled || button.getAttribute("aria-disabled") === "true") return;

    // Use the store's action marker so translated install labels work as well.
    const marked = button.matches('button[jsname="wQO0od"]') &&
      button.closest('[jscontroller="ri2s0b"]');
    const label = (button.getAttribute("aria-label") || button.textContent).trim().replace(/\s+/g, " ");
    const labeled = /^add to chrome$/i.test(label) && button.closest("section")?.querySelector("h1");
    if (!marked && !labeled) return;

    event.preventDefault();
    event.stopImmediatePropagation();
    send("still.install-store-listing");
  }, {capture: true});
})();
)JS";

constexpr std::array tracker_domains{
    L"doubleclick.net", L"googlesyndication.com", L"googleadservices.com",
    L"adnxs.com", L"scorecardresearch.com", L"adsrvr.org",
    L"demdex.net", L"rubiconproject.com", L"criteo.com", L"taboola.com",
    L"outbrain.com", L"quantserve.com", L"casalemedia.com", L"openx.net",
};
std::wstring hostname(std::wstring_view address) {
    const auto origin = web_origin(address);
    const auto slash = origin.find(L"://");
    if (slash == std::wstring::npos) return {};
    std::wstring_view host = std::wstring_view(origin).substr(slash + 3);
    return std::wstring(host.substr(0, host.find(L':')));
}
bool on_domain(std::wstring_view host, std::wstring_view domain) {
    return host == domain || (host.size() > domain.size() && host.ends_with(domain) &&
        host[host.size() - domain.size() - 1] == L'.');
}
std::wstring view_source(ICoreWebView2* view) {
    LPWSTR raw{};
    view->get_Source(&raw);
    return take(raw);
}
std::wstring permission_name(COREWEBVIEW2_PERMISSION_KIND kind) {
    switch (kind) {
    case COREWEBVIEW2_PERMISSION_KIND_MICROPHONE: return L"Microphone";
    case COREWEBVIEW2_PERMISSION_KIND_CAMERA: return L"Camera";
    case COREWEBVIEW2_PERMISSION_KIND_GEOLOCATION: return L"Location";
    case COREWEBVIEW2_PERMISSION_KIND_NOTIFICATIONS: return L"Notifications";
    case COREWEBVIEW2_PERMISSION_KIND_OTHER_SENSORS: return L"Other sensors";
    case COREWEBVIEW2_PERMISSION_KIND_CLIPBOARD_READ: return L"Read clipboard";
    case COREWEBVIEW2_PERMISSION_KIND_MULTIPLE_AUTOMATIC_DOWNLOADS: return L"Multiple automatic downloads";
    case COREWEBVIEW2_PERMISSION_KIND_FILE_READ_WRITE: return L"Read or write selected files";
    default: return L"Additional website capability";
    }
}
Record download_record(ICoreWebView2DownloadOperation* operation) {
    LPWSTR path{};
    operation->get_ResultFilePath(&path);
    auto filename = take(path);
    COREWEBVIEW2_DOWNLOAD_STATE state{};
    operation->get_State(&state);
    return {filename, fs::path(filename).filename().wstring(), int(state)};
}
}

void Browser::initialize_engine() {
    if (environment_ || engine_pending_ || closing_) return;
    engine_start_ = Clock::now();
    auto create = loader_.load();
    if (!create) { engine_error(HRESULT_FROM_WIN32(GetLastError())); return; }
    engine_pending_ = true;
    engine_failed_ = false;
    const auto directory = launch_.directory / L"wv";
    Guard weak = guard();
    auto complete = callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
        [this, weak](HRESULT result, ICoreWebView2Environment* environment) {
        if (!live(weak)) return;
        engine_pending_ = false;
        if (FAILED(result) || !environment) { engine_error(result); return; }
        environment_ = Com(environment);
        if (!environment_ms_) environment_ms_ = elapsed_ms(engine_start_);
        LPWSTR raw{};
        environment_->get_BrowserVersionString(&raw);
        runtime_ = take(raw);
        auto v5 = environment_.as<ICoreWebView2Environment5>();
        if (v5) {
            EventRegistrationToken token{};
            auto exit = callback<ICoreWebView2BrowserProcessExitedEventHandler>(
                [this, weak](ICoreWebView2Environment* sender, ICoreWebView2BrowserProcessExitedEventArgs* args) {
                if (!live(weak) || environment_.get() != sender) return;
                COREWEBVIEW2_BROWSER_PROCESS_EXIT_KIND kind{};
                if (SUCCEEDED(args->get_BrowserProcessExitKind(&kind)) &&
                    kind == COREWEBVIEW2_BROWSER_PROCESS_EXIT_KIND_FAILED)
                    post([this] { recover_engine(); });
            });
            v5->add_BrowserProcessExited(exit.get(), &token);
        }
        schedule_views();
        if (extensions_context_active()) refresh_extensions();
    });
    Com<ICoreWebView2EnvironmentOptions> options;
#ifdef _MSC_VER
    if (!launch_.private_mode) {
        auto settings = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
        if (settings) {
            settings->put_AreBrowserExtensionsEnabled(TRUE);
            options = Com<ICoreWebView2EnvironmentOptions>(settings.Get());
        }
    }
#endif
    HRESULT result = create(nullptr, directory.c_str(), options.get(), complete.get());
    if (FAILED(result)) engine_error(result);
}
void Browser::engine_error(HRESULT hr) {
    engine_failed_ = true;
    engine_pending_ = false;
    for (auto& item : tabs_) {
        if (item.state == ResourceState::Starting) {
            close_view(item);
            item.failed = true;
        }
    }
    wchar_t code[40]{};
    swprintf(code, std::size(code), L"WebView2 error 0x%08lX", static_cast<unsigned long>(hr));
    status_ = code;
    refresh(true);
}
void Browser::recover_engine() {
    if (!environment_ || closing_) return;
    hide_find();
    full_screen(false);
    for (auto& item : tabs_) close_view(item);
    ++environment_epoch_;
    close_extensions();
    pending_creations_ = 0;
    web_profile_.reset();
    environment_.reset();
    if (engine_attempt_++ == 0) {
        status(L"Restarting the web engine…");
        if (auto* item = selected()) load_tab(*item);
        if (extensions_context_active()) refresh_extensions();
    } else {
        engine_error(E_ABORT);
    }
}
void Browser::queue_view(Tab& item) {
    if (item.url == L"about:blank" && !item.popup) return;
    item.state = ResourceState::Starting;
    engine_failed_ = false;
    schedule_views();
}
void Browser::schedule_views() {
    if (closing_ || view_queue_posted_) return;
    view_queue_posted_ = PostMessageW(window_, view_queue_message, 0, 0) != FALSE;
}
void Browser::start_queued_views() {
    view_queue_posted_ = false;
    if (closing_ || engine_failed_) return;
    const auto queued = [](const Tab& item) {
        return item.state == ResourceState::Starting && !item.controller && !item.controller_pending;
    };
    if (!std::any_of(tabs_.begin(), tabs_.end(), queued)) return;
    if (!environment_) { initialize_engine(); return; }
    if (!startup_complete_) return;

    auto* foreground = selected();
    if (foreground && queued(*foreground) && pending_creations_ <= launch_.background_views)
        create_view(*foreground);
    if (foreground && foreground->state == ResourceState::Starting) return;

    // Controller setup includes script registration. Give the selected page
    // its own request even when background controllers occupy every slot.
    std::size_t running = std::count_if(tabs_.begin(), tabs_.end(), [&](const Tab& item) {
        return item.key.id != active_id_ && item.state == ResourceState::Starting && !queued(item);
    });
    const auto limit = pressure_low_ ? 0u : (gaming_ ? 1u : launch_.background_views);
    for (auto& item : tabs_) {
        if (running >= limit || pending_creations_ >= limit) break;
        if (item.key.id == active_id_ || !queued(item)) continue;
        create_view(item);
        if (item.state == ResourceState::Starting) ++running;
    }
}
void Browser::create_view(Tab& item) {
    if (!environment_ || item.controller || item.controller_pending || closing_) return;
    ++item.key.generation;
    item.controller_pending = true;
    const auto key = item.key;
    auto complete = callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
        [this, weak = guard(), key, epoch = environment_epoch_, requested = Clock::now()]
        (HRESULT result, ICoreWebView2Controller* controller) {
        if (!live(weak) || epoch != environment_epoch_) { if (controller) controller->Close(); return; }
        --pending_creations_;
        auto* item = tab(key);
        if (!item) { if (controller) controller->Close(); schedule_views(); return; }
        item->controller_pending = false;
        if (FAILED(result) || !controller) {
            close_view(*item);
            item->failed = true;
            status(L"Could not open a WebView2 tab. Select the tab or retry.");
            refresh(true);
            schedule_views();
            return;
        }
        item->controller = Com(controller);
        controller->put_IsVisible(FALSE);
        if (FAILED(controller->get_CoreWebView2(item->view.put())) || !item->view) {
            close_view(*item);
            item->failed = true;
            refresh(true);
            schedule_views();
            return;
        }
        if (item->key.id == active_id_ && !foreground_controller_ms_)
            foreground_controller_ms_ = elapsed_ms(requested);
        configure_view(*item);
    });
    ++pending_creations_;
    HRESULT hr = E_NOINTERFACE;
    if (launch_.private_mode) {
        auto env = environment_.as<ICoreWebView2Environment10>();
        Com<ICoreWebView2ControllerOptions> options;
        if (env && SUCCEEDED(env->CreateCoreWebView2ControllerOptions(options.put())) && options &&
            SUCCEEDED(options->put_IsInPrivateModeEnabled(TRUE))) {
            hr = env->CreateCoreWebView2ControllerWithOptions(window_, options.get(), complete.get());
        }
    } else {
        hr = environment_->CreateCoreWebView2Controller(window_, complete.get());
    }
    if (FAILED(hr)) {
        --pending_creations_;
        close_view(item);
        item.failed = true;
        status(L"Could not start this tab");
        refresh(true);
        schedule_views();
    }
}
void Browser::apply_web_theme() {
    if (web_profile_) web_profile_->put_PreferredColorScheme(prefs_.theme == 0 && !launch_.private_mode
        ? COREWEBVIEW2_PREFERRED_COLOR_SCHEME_AUTO : dark_
        ? COREWEBVIEW2_PREFERRED_COLOR_SCHEME_DARK : COREWEBVIEW2_PREFERRED_COLOR_SCHEME_LIGHT);
}
void Browser::configure_view(Tab& item) {
    if (launch_.private_mode && (!private_process_ || WaitForSingleObject(private_process_.get(), 0) == WAIT_OBJECT_0)) {
        UINT32 pid{};
        if (SUCCEEDED(item.view->get_BrowserProcessId(&pid)) && pid)
            private_process_.reset(OpenProcess(SYNCHRONIZE, FALSE, pid));
    }
    Com<ICoreWebView2Settings> settings;
    item.view->get_Settings(settings.put());
    if (auto settings3 = settings.as<ICoreWebView2Settings3>())
        settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
    if (settings) {
        settings->put_AreHostObjectsAllowed(FALSE);
        settings->put_IsStatusBarEnabled(TRUE);
        settings->put_AreDefaultScriptDialogsEnabled(FALSE);
        settings->put_IsBuiltInErrorPageEnabled(TRUE);
    }
    if (auto controller = item.controller.as<ICoreWebView2Controller4>())
        controller->put_AllowExternalDrop(FALSE);
    if (!web_profile_) {
        auto view13 = item.view.as<ICoreWebView2_13>();
        if (view13 && SUCCEEDED(view13->get_Profile(web_profile_.put())) && web_profile_) {
            if (launch_.explicit_profile && !launch_.private_mode) {
                const auto folder = launch_.directory / L"Downloads";
                std::error_code error;
                fs::create_directories(folder, error);
                if (!error) web_profile_->put_DefaultDownloadFolderPath(folder.c_str());
            }
            if (!launch_.metrics.empty()) {
                BOOL enabled{};
                if (SUCCEEDED(web_profile_->get_IsInPrivateModeEnabled(&enabled)) && enabled)
                    SetPropW(window_, L"Still.PrivateContext", reinterpret_cast<HANDLE>(1));
            }
            apply_web_theme();
        }
    }
    register_events(item);
    const auto key = item.key;
    auto start = [this, key](bool guarded) {
        auto* ready = tab(key);
        if (!ready) return;
        ready->guard_ready = guarded;
        ready->failed = false;
        ready->state = ResourceState::Active;
        ready->background_since = Clock::now();
        if (ready->key.id == active_id_ && ready_ms_ == 0) {
            ready_ms_ = elapsed_ms(start_);
            SetPropW(window_, L"Still.Ready", reinterpret_cast<HANDLE>(1));
        }
        if (ready->popup) deliver_popup(*ready);
        else if (FAILED(ready->view->Navigate(ready->url.c_str()))) ready->failed = true;
        if (ready->key.id == active_id_) sync_views();
        refresh();
        if (ready->key.id == active_id_ && ready->focus_on_ready && !address_focus_) focus_web();
        manage_timer();
        schedule_views();
    };
    auto guard_installed = callback<ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler>(
        [weak = guard(), start](HRESULT result, LPCWSTR) {
            if (live(weak)) start(SUCCEEDED(result));
        });
    auto script = std::wstring(sleep_guard);
    if (!launch_.private_mode) script += store_listing_click;
    if (FAILED(item.view->AddScriptToExecuteOnDocumentCreated(script.c_str(), guard_installed.get()))) start(false);
}
void Browser::deliver_popup(Tab& item) {
    item.popup->put_NewWindow(item.view.get());
    item.popup->put_Handled(TRUE);
    item.popup_deferral->Complete();
    item.popup.reset();
    item.popup_deferral.reset();
    configure_resources(item);
}
void Browser::close_view(Tab& item) {
    ++item.key.generation;
    if (item.popup_deferral) item.popup_deferral->Complete();
    item.popup_deferral.reset();
    item.popup.reset();
    if (item.controller) item.controller->Close();
    item.view.reset();
    item.controller.reset();
    if (web_profile_ && std::none_of(tabs_.begin(), tabs_.end(), [](const Tab& tab) { return bool(tab.controller); }))
        web_profile_.reset();
    item.state = item.url == L"about:blank" ? ResourceState::Native : ResourceState::Unloaded;
    item.loading = item.guard_ready = item.resource_filters = item.sleep_pending = item.probe_pending = false;
    item.controller_pending = false;
    item.visible = item.back = item.forward = false;
    item.bounds = {};
}
void Browser::reset_document(Tab& item) {
    item.document_ready = false;
    ++item.navigation;
    item.protected_document = false;
    item.next_probe = {};
    item.probe_pending = false;
}
void Browser::configure_resources(Tab& item) {
    if (!item.view || item.popup || item.resource_filters) return;
    item.resource_filters = true;
    auto version = item.view.as<ICoreWebView2_22>();
    if (!version) return;
    EventRegistrationToken token{};
    auto handler = callback<ICoreWebView2WebResourceRequestedEventHandler>(
        [this, weak = guard(), key = item.key](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) {
        if (!live(weak) || !prefs_.blockers || !environment_) return;
        auto* item = tab(key);
        if (!item) return;
        COREWEBVIEW2_WEB_RESOURCE_CONTEXT context{};
        args->get_ResourceContext(&context);
        if (context == COREWEBVIEW2_WEB_RESOURCE_CONTEXT_DOCUMENT) return;
        Com<ICoreWebView2WebResourceRequest> request;
        LPWSTR raw{};
        if (FAILED(args->get_Request(request.put())) || !request || FAILED(request->get_Uri(&raw))) return;
        const auto host = hostname(take(raw));
        for (auto* domain : tracker_domains) {
            if (!on_domain(host, domain) || on_domain(hostname(item->url), domain)) continue;
            Com<ICoreWebView2WebResourceResponse> blocked;
            if (SUCCEEDED(environment_->CreateWebResourceResponse(nullptr, 204, L"No Content",
                L"Cache-Control: no-store\r\n", blocked.put()))) {
                args->put_Response(blocked.get());
            }
            return;
        }
    });
    if (FAILED(item.view->add_WebResourceRequested(handler.get(), &token))) return;
    for (auto* domain : tracker_domains) {
        for (auto* prefix : {L"*://", L"*://*."}) {
            auto filter = std::wstring(prefix) + domain + L"/*";
            version->AddWebResourceRequestedFilterWithRequestSourceKinds(filter.c_str(),
                COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL, COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL);
        }
    }
}
void Browser::register_events(Tab& item) {
    auto& view = item.view;
    const auto weak = guard();
    const auto key = item.key;
    EventRegistrationToken token{};

    auto starting = callback<ICoreWebView2NavigationStartingEventHandler>(
        [this, weak, key](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) {
            if (!live(weak)) return;
            auto* item = tab(key);
            if (!item) return;
            LPWSTR raw{};
            args->get_Uri(&raw);
            auto url = take(raw);
            if (url != L"about:blank" && !web_url(url)) {
                args->put_Cancel(TRUE);
                return;
            }
            BOOL redirected{};
            args->get_IsRedirected(&redirected);
            if (!redirected) reset_document(*item);
            item->loading = true;
            item->failed = false;
            item->url = std::move(url);
            if (item->key.id == active_id_) { sync_address(); refresh(true); }
        });
    view->add_NavigationStarting(starting.get(), &token);
    auto source = callback<ICoreWebView2SourceChangedEventHandler>(
        [this, weak, key](ICoreWebView2* sender, ICoreWebView2SourceChangedEventArgs*) {
            if (!live(weak)) return;
            auto* item = tab(key);
            if (!item) return;
            auto source = view_source(sender);
            if (source == L"about:blank" || web_url(source)) item->url = std::move(source);
            if (item->key.id == active_id_) sync_address();
            if (item->url != L"about:blank") save_soon();
            refresh();
        });
    view->add_SourceChanged(source.get(), &token);
    auto completed = callback<ICoreWebView2NavigationCompletedEventHandler>(
        [this, weak, key](ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs* args) {
            if (!live(weak)) return;
            auto* item = tab(key);
            if (!item) return;
            item->loading = false;
            BOOL success{};
            args->get_IsSuccess(&success);
            item->document_ready = success != FALSE;
            if (success && item->key.id == active_id_ && item->url != L"about:blank" && !first_navigation_ms_)
                first_navigation_ms_ = elapsed_ms(start_);
            if (!success) {
                auto current = view_source(sender);
                if (current == L"about:blank" || web_url(current)) item->url = std::move(current);
            }
            item->protected_document = item->protected_document || !success;
            LPWSTR title{};
            sender->get_DocumentTitle(&title);
            auto label = take(title);
            if (item->url == L"about:blank") item->title = L"New tab";
            else if (!label.empty()) item->title = std::move(label);
            else item->title = web_origin(item->url);
            if (success && store_ && web_url(item->url) && item->last_visit != item->url) {
                item->last_visit = item->url;
                store_->put(Collection::History, {item->url, item->title});
                if (panel_ == Panel::History) store_->list(Collection::History);
            }
            if (item->key.id == active_id_) {
                if (success) status_.clear();
                sync_address();
            }
            if (session_touched_ || item->url != L"about:blank") save_soon();
            if (item->key.id == active_id_) sync_views();
            refresh();
            manage_timer();
        });
    view->add_NavigationCompleted(completed.get(), &token);
    auto title = callback<ICoreWebView2DocumentTitleChangedEventHandler>(
        [this, weak, key](ICoreWebView2* sender, IUnknown*) {
            if (!live(weak)) return;
            auto* item = tab(key);
            if (!item || item->url == L"about:blank") return;
            LPWSTR raw{};
            sender->get_DocumentTitle(&raw);
            if (auto value = take(raw); !value.empty()) item->title = std::move(value);
            save_soon();
            refresh();
        });
    view->add_DocumentTitleChanged(title.get(), &token);
    auto history = callback<ICoreWebView2HistoryChangedEventHandler>(
        [this, weak, key](ICoreWebView2* sender, IUnknown*) {
            if (!live(weak)) return;
            auto* item = tab(key);
            if (!item) return;
            BOOL enabled{};
            item->back = SUCCEEDED(sender->get_CanGoBack(&enabled)) && enabled;
            item->forward = SUCCEEDED(sender->get_CanGoForward(&enabled)) && enabled;
            if (item->key.id == active_id_) refresh();
        });
    view->add_HistoryChanged(history.get(), &token);
    auto popup = callback<ICoreWebView2NewWindowRequestedEventHandler>(
        [this, weak, key](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) {
            if (!live(weak)) return;
            BOOL user{};
            args->get_IsUserInitiated(&user);
            LPWSTR raw{};
            args->get_Uri(&raw);
            auto url = take(raw);
            args->put_Handled(TRUE);
            if (!user || (!web_url(url) && url != L"about:blank" && !url.empty()) || tabs_.size() >= 256) return;
            Com<ICoreWebView2Deferral> deferral;
            if (FAILED(args->GetDeferral(deferral.put())) || !deferral) return;
            post([this, key, args = Com(args), deferral = std::move(deferral), url = std::move(url)]() mutable {
                if (!tab(key)) { deferral->Complete(); return; }
                auto* child = new_tab(url.empty() ? L"about:blank" : url, false);
                if (!child) { deferral->Complete(); return; }
                child->popup = std::move(args);
                child->popup_deferral = std::move(deferral);
                select_tab(tabs_.size() - 1);
            });
        });
    view->add_NewWindowRequested(popup.get(), &token);
    auto permissions = callback<ICoreWebView2PermissionRequestedEventHandler>(
        [this, weak, key](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) {
            if (live(weak)) on_permission(key, args);
        });
    view->add_PermissionRequested(permissions.get(), &token);
    auto script_dialog = callback<ICoreWebView2ScriptDialogOpeningEventHandler>(
        [this, weak, key](ICoreWebView2*, ICoreWebView2ScriptDialogOpeningEventArgs* args) {
            if (live(weak)) on_script_dialog(key, args);
        });
    view->add_ScriptDialogOpening(script_dialog.get(), &token);
    if (auto auth = view.as<ICoreWebView2_10>()) {
        const auto handler = callback<ICoreWebView2BasicAuthenticationRequestedEventHandler>(
            [this, weak, key](ICoreWebView2*, ICoreWebView2BasicAuthenticationRequestedEventArgs* args) {
                if (live(weak)) on_http_auth(key, args);
            });
        auth->add_BasicAuthenticationRequested(handler.get(), &token);
    }
    if (auto context = view.as<ICoreWebView2_11>()) {
        const auto handler = callback<ICoreWebView2ContextMenuRequestedEventHandler>(
            [this, weak, key](ICoreWebView2*, ICoreWebView2ContextMenuRequestedEventArgs* args) {
                if (live(weak)) on_web_menu(key, args);
            });
        context->add_ContextMenuRequested(handler.get(), &token);
    }
    if (auto v4 = view.as<ICoreWebView2_4>()) {
        auto handler = callback<ICoreWebView2DownloadStartingEventHandler>(
            [this, weak, key](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) {
                if (live(weak)) on_download(key, args);
            });
        v4->add_DownloadStarting(handler.get(), &token);
    }
    if (auto v18 = view.as<ICoreWebView2_18>()) {
        auto launch = callback<ICoreWebView2LaunchingExternalUriSchemeEventHandler>(
            [](ICoreWebView2*, ICoreWebView2LaunchingExternalUriSchemeEventArgs* args) { args->put_Cancel(TRUE); });
        v18->add_LaunchingExternalUriScheme(launch.get(), &token);
    }
    if (auto v27 = view.as<ICoreWebView2_27>()) {
        auto capture = callback<ICoreWebView2ScreenCaptureStartingEventHandler>(
            [this, weak, key](ICoreWebView2*, ICoreWebView2ScreenCaptureStartingEventArgs* args) {
            if (!live(weak)) return;
            if (auto* item = tab(key); item && item->key.id == active_id_) item->protected_document = true;
            else args->put_Cancel(TRUE);
        });
        v27->add_ScreenCaptureStarting(capture.get(), &token);
    }
    auto messages = callback<ICoreWebView2WebMessageReceivedEventHandler>(
        [this, weak, key](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) {
            if (!live(weak)) return;
            LPWSTR raw{};
            if (FAILED(args->TryGetWebMessageAsString(&raw))) return;
            const auto message = take(std::exchange(raw, nullptr));
            auto* item = tab(key);
            if (!item) return;
            if (message == L"still.protect") {
                item->protected_document = true;
                if (item->sleep_pending || item->state == ResourceState::Suspended) resume(*item);
                manage_timer();
                return;
            }
            if (message != L"still.install-store-listing" || launch_.private_mode || key.id != active_id_ ||
                FAILED(args->get_Source(&raw))) return;
            const auto id = chrome_store_listing_id(take(raw));
            if (id.empty() || chrome_store_listing_id(item->url) != id) return;
            post([this, key, navigation = item->navigation, id] {
                const auto* current = tab(key);
                if (current && current->view && key.id == active_id_ && current->navigation == navigation &&
                    chrome_store_listing_id(view_source(current->view.get())) == id)
                    command(AddListingExtension);
            });
        });
    view->add_WebMessageReceived(messages.get(), &token);
    if (auto v8 = view.as<ICoreWebView2_8>()) {
        auto audio = callback<ICoreWebView2IsDocumentPlayingAudioChangedEventHandler>(
            [this, weak, key](ICoreWebView2* sender, IUnknown*) {
                if (!live(weak)) return;
                auto* item = tab(key);
                auto version = Com(sender).as<ICoreWebView2_8>();
                BOOL playing{};
                if (item && version && SUCCEEDED(version->get_IsDocumentPlayingAudio(&playing)) && playing) {
                    item->protected_document = true;
                    if (item->sleep_pending || item->state == ResourceState::Suspended) resume(*item);
                    manage_timer();
                }
            });
        v8->add_IsDocumentPlayingAudioChanged(audio.get(), &token);
    }
    auto crash = callback<ICoreWebView2ProcessFailedEventHandler>(
        [this, weak, key](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) {
            if (!live(weak)) return;
            COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
            args->get_ProcessFailedKind(&kind);
            if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED) {
                post([this, key] {
                    auto* item = tab(key);
                    if (!item) return;
                    if (item->key.id == active_id_) { hide_find(); full_screen(false); }
                    close_view(*item);
                    item->failed = true;
                    refresh(true);
                    schedule_views();
                });
            }
        });
    view->add_ProcessFailed(crash.get(), &token);
    auto fullscreen = callback<ICoreWebView2ContainsFullScreenElementChangedEventHandler>(
        [this, weak, key](ICoreWebView2* sender, IUnknown*) {
            if (!live(weak)) return;
            BOOL full{};
            auto* item = tab(key);
            if (item && item->key.id == active_id_ && SUCCEEDED(sender->get_ContainsFullScreenElement(&full)))
                post([this, key, full] { if (auto* item = tab(key); item && item->key.id == active_id_) full_screen(full != FALSE); });
        });
    view->add_ContainsFullScreenElementChanged(fullscreen.get(), &token);
    auto keys = callback<ICoreWebView2AcceleratorKeyPressedEventHandler>(
        [this, weak, key](ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs* args) {
            if (!live(weak)) return;
            COREWEBVIEW2_KEY_EVENT_KIND kind{};
            UINT code{};
            args->get_KeyEventKind(&kind);
            args->get_VirtualKey(&code);
            if (kind != COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN && kind != COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN) return;
            if (auto* item = tab(key); !item || item->key.id != active_id_) return;
            const int command_id = key_command(code, GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0,
                GetKeyState(VK_MENU) < 0);
            if (!command_id || (command_id == HideFind && !find_visible_ && panel_ == Panel::None && !fullscreen_)) return;
            args->put_Handled(TRUE);
            PostMessageW(window_, WM_COMMAND, static_cast<WPARAM>(command_id), 0);
        });
    item.controller->add_AcceleratorKeyPressed(keys.get(), &token);
    configure_resources(item);
}
void Browser::on_permission(ViewKey key, ICoreWebView2PermissionRequestedEventArgs* args) {
    if (auto v3 = Com(args).as<ICoreWebView2PermissionRequestedEventArgs3>()) v3->put_SavesInProfile(FALSE);
    if (auto v2 = Com(args).as<ICoreWebView2PermissionRequestedEventArgs2>()) v2->put_Handled(TRUE);
    args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
    auto* item = tab(key);
    if (!item) return;
    LPWSTR raw{};
    args->get_Uri(&raw);
    const auto origin = web_origin(take(raw));
    if (origin.empty()) return;
    COREWEBVIEW2_PERMISSION_KIND kind{};
    if (FAILED(args->get_PermissionKind(&kind))) return;
    if (kind == COREWEBVIEW2_PERMISSION_KIND_CAMERA || kind == COREWEBVIEW2_PERMISSION_KIND_MICROPHONE)
        item->protected_document = true;
    const auto saved = std::find_if(permissions_.begin(), permissions_.end(), [&](const Record& row) {
        return row.url == origin && row.detail == int(kind);
    });
    if (saved != permissions_.end()) {
        args->put_State(saved->label == L"Allow" ? COREWEBVIEW2_PERMISSION_STATE_ALLOW : COREWEBVIEW2_PERMISSION_STATE_DENY);
        return;
    }
    if (item->key.id != active_id_) return;
    auto deferral = defer_prompt(args);
    if (!deferral) return;
    const auto navigation = item->navigation;
    post([this, key, navigation, origin, kind, args = Com(args), deferral = std::move(deferral)] {
        auto* current = tab(key);
        if (current && current->key.id == active_id_ && current->navigation == navigation) {
            PromptSpec spec;
            spec.title = permission_name(kind);
            spec.detail = origin + (launch_.private_mode
                ? L"\n\nDecisions apply for this private session." : L"\n\nAllow or block this request from the site.");
            spec.buttons = {{IDCANCEL, L"Block once"},
                {IDNO, launch_.private_mode ? L"Block for session" : L"Always block"},
                {IDYES, launch_.private_mode ? L"Allow for session" : L"Always allow"}};
            spec.primary = IDYES;
            spec.enter = IDCANCEL;
            const auto answer = ask(std::move(spec)).action;
            current = tab(key);
            if (current && current->key.id == active_id_ && current->navigation == navigation &&
                (answer == IDYES || answer == IDNO)) {
                const bool allow = answer == IDYES;
                args->put_State(allow ? COREWEBVIEW2_PERMISSION_STATE_ALLOW : COREWEBVIEW2_PERMISSION_STATE_DENY);
                Record rule{origin, allow ? L"Allow" : L"Block", int(kind)};
                permissions_.push_back(rule);
                if (store_) store_->put(Collection::Permissions, std::move(rule));
                if (panel_ == Panel::Permissions) refresh();
            }
        }
    });
}
void Browser::on_script_dialog(ViewKey key, ICoreWebView2ScriptDialogOpeningEventArgs* args) {
    const auto* item = tab(key);
    if (!item || key.id != active_id_) return;
    COREWEBVIEW2_SCRIPT_DIALOG_KIND kind{};
    if (FAILED(args->get_Kind(&kind))) return;
    LPWSTR raw{};
    args->get_Uri(&raw);
    auto origin = web_origin(take(std::exchange(raw, nullptr)));
    args->get_Message(&raw);
    auto text = take(std::exchange(raw, nullptr));
    if (text.size() > 16000) text = text.substr(0, 15999) + L"…";
    args->get_DefaultText(&raw);
    auto initial = take(raw);
    if (initial.size() > 32768) initial.resize(32768);
    auto deferral = defer_prompt(args);
    if (!deferral) return;
    const auto navigation = item->navigation;
    post([this, key, navigation, kind, origin = std::move(origin), text = std::move(text), initial = std::move(initial),
            args = Com(args), deferral = std::move(deferral)]() mutable {
        const auto* current = tab(key);
        if (current && key.id == active_id_ && current->navigation == navigation) {
            PromptSpec spec;
            spec.title = kind == COREWEBVIEW2_SCRIPT_DIALOG_KIND_BEFOREUNLOAD ? L"Leave this page?" : L"Message from a website";
            spec.detail = origin.empty() ? text : origin + L"\n\n" + text;
            if (kind == COREWEBVIEW2_SCRIPT_DIALOG_KIND_PROMPT)
                spec.fields.push_back({L"Response", std::move(initial)});
            if (kind != COREWEBVIEW2_SCRIPT_DIALOG_KIND_ALERT)
                spec.buttons.push_back({IDCANCEL, kind == COREWEBVIEW2_SCRIPT_DIALOG_KIND_BEFOREUNLOAD ? L"Stay" : L"Cancel"});
            spec.buttons.push_back({IDOK, kind == COREWEBVIEW2_SCRIPT_DIALOG_KIND_BEFOREUNLOAD ? L"Leave" : L"OK"});
            spec.primary = IDOK;
            spec.enter = kind == COREWEBVIEW2_SCRIPT_DIALOG_KIND_BEFOREUNLOAD ? IDCANCEL : IDOK;
            auto answer = ask(std::move(spec));
            current = tab(key);
            if (answer.action == IDOK && current && key.id == active_id_ && current->navigation == navigation) {
                if (kind == COREWEBVIEW2_SCRIPT_DIALOG_KIND_PROMPT)
                    args->put_ResultText(answer.values.front().c_str());
                args->Accept();
            }
        }
    });
}

void Browser::on_http_auth(ViewKey key, ICoreWebView2BasicAuthenticationRequestedEventArgs* args) {
    args->put_Cancel(TRUE);
    const auto* item = tab(key);
    if (!item || key.id != active_id_) return;
    LPWSTR raw{};
    args->get_Uri(&raw);
    auto origin = web_origin(take(raw));
    if (origin.empty()) return;
    auto deferral = defer_prompt(args);
    if (!deferral) return;
    const auto navigation = item->navigation;
    post([this, key, navigation, origin = std::move(origin), args = Com(args), deferral = std::move(deferral)] {
        const auto* current = tab(key);
        if (current && key.id == active_id_ && current->navigation == navigation) {
            PromptSpec spec;
            spec.title = L"Website sign-in";
            spec.detail = origin;
            spec.fields = {{L"Username", L""}, {L"Password", L"", 32768, true}};
            spec.buttons = {{IDCANCEL, L"Cancel"}, {IDOK, L"Sign in"}};
            spec.primary = spec.enter = IDOK;
            auto answer = ask(std::move(spec));
            current = tab(key);
            if (answer.action == IDOK) {
                Com<ICoreWebView2BasicAuthenticationResponse> response;
                if (current && key.id == active_id_ && current->navigation == navigation &&
                    SUCCEEDED(args->get_Response(response.put())) && response &&
                    SUCCEEDED(response->put_UserName(answer.values[0].c_str())) &&
                    SUCCEEDED(response->put_Password(answer.values[1].c_str())))
                    args->put_Cancel(FALSE);
                auto& password = answer.values[1];
                SecureZeroMemory(password.data(), password.size() * sizeof(wchar_t));
            }
        }
    });
}

void Browser::on_web_menu(ViewKey key, ICoreWebView2ContextMenuRequestedEventArgs* args) {
    args->put_Handled(TRUE);
    const auto* item = tab(key);
    if (!item || key.id != active_id_) return;
    POINT location{};
    Com<ICoreWebView2ContextMenuItemCollection> menu;
    if (FAILED(args->get_Location(&location)) || FAILED(args->get_MenuItems(menu.put())) || !menu) return;
    auto deferral = defer_prompt(args);
    if (!deferral) return;
    auto bounds = chrome_->content_rect();
    const auto anchor = chrome_->screen_point(bounds.left + location.x, bounds.top + location.y);
    const auto navigation = item->navigation;
    post([this, key, navigation, anchor, menu = std::move(menu), args = Com(args), deferral = std::move(deferral)]() mutable {
        const auto valid = [&] {
            const auto* current = tab(key);
            return current && key.id == active_id_ && current->navigation == navigation && panel_ == Panel::None;
        };
        std::vector<Com<ICoreWebView2ContextMenuItemCollection>> levels;
        levels.push_back(std::move(menu));
        while (valid()) {
            PromptSpec spec;
            spec.anchor = anchor;
            if (levels.size() > 1) spec.items.push_back({-1, L"Back"});
            UINT32 count{};
            levels.back()->get_Count(&count);
            for (UINT32 i = 0; i < count; ++i) {
                Com<ICoreWebView2ContextMenuItem> entry;
                if (FAILED(levels.back()->GetValueAtIndex(i, entry.put())) || !entry) continue;
                auto kind = COREWEBVIEW2_CONTEXT_MENU_ITEM_KIND_COMMAND;
                entry->get_Kind(&kind);
                if (kind == COREWEBVIEW2_CONTEXT_MENU_ITEM_KIND_SEPARATOR) { spec.items.push_back({}); continue; }
                LPWSTR raw{};
                entry->get_Label(&raw);
                const auto label = take(std::exchange(raw, nullptr));
                std::wstring clean;
                for (size_t j = 0; j < label.size(); ++j) {
                    if (label[j] != L'&') clean += label[j];
                    else if (j + 1 < label.size() && label[j+1] == L'&') clean += label[++j];
                }
                entry->get_ShortcutKeyDescription(&raw);
                auto hint = take(raw);
                if (kind == COREWEBVIEW2_CONTEXT_MENU_ITEM_KIND_SUBMENU) hint = L"›";
                BOOL enabled{}, checked{};
                entry->get_IsEnabled(&enabled);
                entry->get_IsChecked(&checked);
                spec.items.push_back({int(i) + 1, std::move(clean), std::move(hint), enabled != FALSE, checked != FALSE});
            }
            const auto action = ask(std::move(spec)).action;
            if (!action || !valid()) break;
            if (action == -1) { levels.pop_back(); continue; }
            Com<ICoreWebView2ContextMenuItem> item;
            if (FAILED(levels.back()->GetValueAtIndex(UINT32(action - 1), item.put())) || !item) break;
            auto kind = COREWEBVIEW2_CONTEXT_MENU_ITEM_KIND_COMMAND;
            item->get_Kind(&kind);
            if (kind == COREWEBVIEW2_CONTEXT_MENU_ITEM_KIND_SUBMENU) {
                Com<ICoreWebView2ContextMenuItemCollection> entries;
                if (FAILED(item->get_Children(entries.put())) || !entries) break;
                levels.push_back(std::move(entries));
            } else {
                INT32 command_id{};
                if (SUCCEEDED(item->get_CommandId(&command_id))) args->put_SelectedCommandId(command_id);
                break;
            }
        }
    });
}
void Browser::on_download(ViewKey key, ICoreWebView2DownloadStartingEventArgs* args) {
    Com<ICoreWebView2DownloadOperation> operation;
    if (FAILED(args->get_DownloadOperation(operation.put())) || !operation) return;
    args->put_Handled(TRUE);
    auto row = download_record(operation.get());
    Download download{key.id, row.url, operation};
    auto change = callback<ICoreWebView2StateChangedEventHandler>(
        [this, weak = guard()](ICoreWebView2DownloadOperation* sender, IUnknown*) {
            if (live(weak)) post([this, current = Com(sender)] { download_update(current.get()); clean_downloads(); });
        });
    operation->add_StateChanged(change.get(), &download.state_token);
    downloads_.push_back(std::move(download));
    download_update(operation.get());
    manage_timer();
}
void Browser::download_update(ICoreWebView2DownloadOperation* operation) {
    auto record = download_record(operation);
    if (record.url.empty()) return;
    if (store_) store_->put(Collection::Downloads, record);
    else {
        std::erase_if(private_downloads_, [&](const Record& row) { return row.url == record.url; });
        private_downloads_.insert(private_downloads_.begin(), std::move(record));
    }
    if (panel_ == Panel::Downloads) refresh_panel();
}
void Browser::clean_downloads() {
    std::erase_if(downloads_, [](const Download& item) {
        COREWEBVIEW2_DOWNLOAD_STATE state{};
        if (FAILED(item.operation->get_State(&state)) || state == COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS) return false;
        item.operation->remove_StateChanged(item.state_token);
        return true;
    });
}
bool Browser::tab_downloading(uint32_t id) const {
    return std::any_of(downloads_.begin(), downloads_.end(), [id](const Download& item) {
        if (item.tab_id != id) return false;
        COREWEBVIEW2_DOWNLOAD_STATE state{};
        return FAILED(item.operation->get_State(&state)) || state == COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS;
    });
}
} // namespace still
