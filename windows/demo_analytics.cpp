#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "demo_analytics.h"

#include <shellapi.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>

namespace {

constexpr const wchar_t* kHost = L"snapbeauty.cn";
constexpr const wchar_t* kPath = L"/u/api/send";
constexpr const char* kWebsiteId = "5e7082a6-7119-4919-8d16-dcdba90da963";
constexpr const char* kHostname = "www.snapbeauty.cn";
constexpr const char* kPlatform = "windows";
constexpr const char* kVirtualUrl = "/demo-app/windows";
constexpr const char* kAppVersion = "1.4.8";
constexpr const wchar_t* kUtmCampaignW = L"demo_v148";
constexpr double kPerfWindowSec = 5.0;

std::string JsonEscape(const std::string& input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char c : input) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::string DetectLanguage() {
    wchar_t locale[LOCALE_NAME_MAX_LENGTH] = {};
    if (GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH) > 0) {
        std::string s = WideToUtf8(locale);
        if (!s.empty()) return s;
    }
    return "zh-CN";
}

std::string DetectScreen() {
    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    if (w <= 0 || h <= 0) return "0x0";
    return std::to_string(w) + "x" + std::to_string(h);
}

std::string DetectOsMajor() {
    return "10";
}

const char* ResolutionBucket(int width, int height) {
    if (width <= 0 || height <= 0) return "other";
    int s = std::min(width, height);
    int l = std::max(width, height);
    if (s >= 680 && s <= 760 && l >= 1200 && l <= 1360) return "720p";
    if (s >= 1020 && s <= 1120 && l >= 1880 && l <= 2000) return "1080p";
    return "other";
}

const char* FpsBucket(double fps) {
    if (fps < 20.0) return "<20";
    if (fps < 28.0) return "20-28";
    return "28-30+";
}

const char* FrameMsBucket(double ms) {
    if (ms < 20.0) return "<20ms";
    if (ms < 30.0) return "20-30ms";
    if (ms < 45.0) return "30-45ms";
    return ">45ms";
}

const char* StayBucket(long long seconds) {
    if (seconds < 15) return "<15s";
    if (seconds < 60) return "15-60s";
    if (seconds < 180) return "1-3m";
    return ">3m";
}

std::filesystem::path ConfigFilePath() {
    wchar_t base[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    std::filesystem::path root = (n > 0 && n < MAX_PATH) ? std::filesystem::path(base) : std::filesystem::temp_directory_path();
    std::filesystem::path dir = root / L"SnapBeautySamples";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir / L"analytics.cfg";
}

bool LoadUserEnabled() {
    std::ifstream in(ConfigFilePath());
    if (!in) return true;
    std::string line;
    if (std::getline(in, line)) {
        if (line.find("enabled=0") != std::string::npos) return false;
    }
    return true;
}

void SaveUserEnabled(bool enabled) {
    std::ofstream out(ConfigFilePath(), std::ios::trunc);
    if (out) out << (enabled ? "enabled=1\n" : "enabled=0\n");
}

void PostJsonWinHttp(const std::string& body) {
    HINTERNET hSession = WinHttpOpen(
        L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 SnapBeautyDemo/1.4.8",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return;
    WinHttpSetTimeouts(hSession, 2000, 2000, 2000, 3000);

    HINTERNET hConnect = WinHttpConnect(hSession, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (hConnect) {
        HINTERNET hRequest = WinHttpOpenRequest(
            hConnect, L"POST", kPath, nullptr, WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (hRequest) {
            const wchar_t* headers =
                L"Content-Type: application/json; charset=utf-8\r\n"
                L"x-umami-website-id: 5e7082a6-7119-4919-8d16-dcdba90da963\r\n"
                L"x-umami-hostname: www.snapbeauty.cn\r\n";
            if (WinHttpSendRequest(
                    hRequest, headers, (DWORD)-1L,
                    const_cast<char*>(body.data()), (DWORD)body.size(),
                    (DWORD)body.size(), 0)) {
                WinHttpReceiveResponse(hRequest, nullptr);
            }
            WinHttpCloseHandle(hRequest);
        }
        WinHttpCloseHandle(hConnect);
    }
    WinHttpCloseHandle(hSession);
}

constexpr int kCtrlCheckbox = 1001;
constexpr int kCtrlTrial = 1002;
constexpr int kCtrlDocs = 1003;
constexpr int kCtrlChat = 1004;
constexpr int kCtrlClose = 1005;

struct AboutDialogState {
    DemoAnalytics* analytics = nullptr;
    HWND owner = nullptr;
    bool closed = false;
};

LRESULT CALLBACK AboutWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<AboutDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_NCCREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (!st || !st->analytics) return 0;
        if (id == kCtrlCheckbox) {
            BOOL checked = SendMessageW(reinterpret_cast<HWND>(lp), BM_GETCHECK, 0, 0) == BST_CHECKED;
            st->analytics->SetEnabled(checked != FALSE);
            return 0;
        }
        if (id == kCtrlTrial) {
            st->analytics->OpenCta(st->owner, "trial");
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == kCtrlDocs) {
            st->analytics->OpenCta(st->owner, "api_docs");
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == kCtrlChat) {
            st->analytics->OpenCta(st->owner, "chat");
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == kCtrlClose || id == IDCANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (st) st->closed = true;
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

} // namespace

struct DemoAnalytics::Impl {
    struct WorkerState {
        std::mutex mutex;
        std::condition_variable cv;
        std::condition_variable doneCv;
        std::deque<std::string> pending;
        bool stop = false;
        bool finished = false;
    };

    std::mutex stateMutex;
    std::mutex perfMutex;
    std::shared_ptr<WorkerState> workerState = std::make_shared<WorkerState>();
    std::thread worker;
    bool workerStarted = false;

    bool releaseBuild = false;
    bool forceUpload = false;
    bool userEnabled = true;
    bool launchReported = false;
    bool cameraReported = false;
    bool depthReported = false;
    std::set<std::string> triedModules;
    std::chrono::steady_clock::time_point sessionStart = std::chrono::steady_clock::now();
    std::string lang = DetectLanguage();
    std::string screen = DetectScreen();
    std::string osMajor = DetectOsMajor();

    int perfReportsSent = 0;
    bool perfHeavyTriggered = false;
    bool perfWindowActive = false;
    std::chrono::steady_clock::time_point perfWindowStart;
    int perfFrameCount = 0;
    double perfFrameMsSum = 0.0;

    Impl() {
#ifdef _DEBUG
        releaseBuild = false;
#else
        releaseBuild = true;
#endif
        wchar_t envBuf[16] = {};
        if (GetEnvironmentVariableW(L"SNAPBEAUTY_ANALYTICS_FORCE_SEND", envBuf, 16) > 0 && envBuf[0] == L'1') {
            forceUpload = true;
        }
        userEnabled = LoadUserEnabled();
        workerStarted = true;
        auto ws = workerState;
        worker = std::thread([ws]() {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
            for (;;) {
                std::string payload;
                {
                    std::unique_lock<std::mutex> lock(ws->mutex);
                    ws->cv.wait(lock, [&ws]() { return ws->stop || !ws->pending.empty(); });
                    if (ws->pending.empty()) {
                        if (ws->stop) break;
                        continue;
                    }
                    payload = std::move(ws->pending.front());
                    ws->pending.pop_front();
                }
                PostJsonWinHttp(payload);
            }
            {
                std::lock_guard<std::mutex> lock(ws->mutex);
                ws->finished = true;
            }
            ws->doneCv.notify_all();
        });
    }

    void EnqueueEvent(const char* name, const std::string& dataJson) {
        bool enabled = false;
        bool allowNetwork = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            enabled = userEnabled;
            allowNetwork = releaseBuild || forceUpload;
        }
        if (!enabled) return;

        std::ostringstream oss;
        oss << "{\"type\":\"event\",\"payload\":{"
            << "\"website\":\"" << kWebsiteId << "\","
            << "\"hostname\":\"" << kHostname << "\","
            << "\"url\":\"" << kVirtualUrl << "\","
            << "\"language\":\"" << JsonEscape(lang) << "\","
            << "\"screen\":\"" << JsonEscape(screen) << "\","
            << "\"name\":\"" << JsonEscape(name) << "\","
            << "\"data\":" << dataJson
            << "}}";
        std::string body = oss.str();

        if (!allowNetwork) {
            std::fprintf(stderr, "[DemoAnalytics][dry-run] %s %s\n", name, body.c_str());
            return;
        }
        {
            std::lock_guard<std::mutex> lock(workerState->mutex);
            if (workerState->stop || workerState->pending.size() >= 32) return;
            workerState->pending.push_back(std::move(body));
        }
        workerState->cv.notify_one();
    }
};

DemoAnalytics& DemoAnalytics::Instance() {
    static DemoAnalytics instance;
    return instance;
}

const wchar_t* DemoAnalytics::PrivacyNotice() {
    return L"\u672c\u4f53\u9a8c\u5305\u4ec5\u4e0a\u62a5\u533f\u540d\u529f\u80fd\u4f53\u9a8c\u4e0e\u5e27\u7387\u5206\u6876\u7edf\u8ba1\uff08\u4e0d\u542b\u8bbe\u5907\u552f\u4e00\u6807\u8bc6\u4e0e\u753b\u9762\u6570\u636e\uff09\uff0c\u6b63\u5f0f\u4ea4\u4ed8\u7684 SDK \u4e0d\u542b\u4efb\u4f55\u7edf\u8ba1\u4e0a\u62a5";
}

DemoAnalytics::DemoAnalytics() : impl_(new Impl()) {}

DemoAnalytics::~DemoAnalytics() {
    Shutdown(1000);
    delete impl_;
}

bool DemoAnalytics::IsEnabled() const {
    std::lock_guard<std::mutex> lock(impl_->stateMutex);
    return impl_->userEnabled;
}

void DemoAnalytics::SetEnabled(bool enabled) {
    {
        std::lock_guard<std::mutex> lock(impl_->stateMutex);
        impl_->userEnabled = enabled;
    }
    SaveUserEnabled(enabled);
}

void DemoAnalytics::SetForceUploadForTesting(bool enabled) {
    std::lock_guard<std::mutex> lock(impl_->stateMutex);
    impl_->forceUpload = enabled;
}

void DemoAnalytics::TrackAppLaunch() {
    {
        std::lock_guard<std::mutex> lock(impl_->stateMutex);
        if (impl_->launchReported) return;
        impl_->launchReported = true;
    }
    std::ostringstream d;
    d << "{\"platform\":\"" << kPlatform << "\","
      << "\"app_version\":\"" << kAppVersion << "\","
      << "\"os_major\":\"" << JsonEscape(impl_->osMajor) << "\","
      << "\"lang\":\"" << JsonEscape(impl_->lang) << "\"}";
    impl_->EnqueueEvent("demo_app_launch", d.str());
}

void DemoAnalytics::TrackCameraReady(const char* status, const char* errorCode, int width, int height) {
    {
        std::lock_guard<std::mutex> lock(impl_->stateMutex);
        if (impl_->cameraReported) return;
        impl_->cameraReported = true;
    }
    std::string st = status ? status : "init_error";
    std::string err = (errorCode && *errorCode) ? errorCode : "none";
    std::ostringstream d;
    d << "{\"platform\":\"" << kPlatform << "\","
      << "\"status\":\"" << JsonEscape(st) << "\","
      << "\"error_code\":\"" << JsonEscape(err) << "\","
      << "\"resolution\":\"" << ResolutionBucket(width, height) << "\"}";
    impl_->EnqueueEvent("demo_camera_ready", d.str());
}

void DemoAnalytics::TrackFeatureTry(const char* module, const char* preset) {
    if (!module || !*module) return;
    std::string mod(module);
    {
        std::lock_guard<std::mutex> lock(impl_->stateMutex);
        if (!impl_->triedModules.insert(mod).second) return;
    }
    if (mod == "avatar_3d" || mod == "segmentation" || mod == "sticker" ||
        mod == "gesture" || mod == "multi_face") {
        std::lock_guard<std::mutex> lock(impl_->perfMutex);
        if (!impl_->perfHeavyTriggered && impl_->perfReportsSent == 1) {
            impl_->perfHeavyTriggered = true;
            impl_->perfWindowActive = false;
            impl_->perfFrameCount = 0;
            impl_->perfFrameMsSum = 0.0;
        }
    }
    std::string p = (preset && *preset) ? preset : "default";
    std::ostringstream d;
    d << "{\"platform\":\"" << kPlatform << "\","
      << "\"module\":\"" << JsonEscape(mod) << "\","
      << "\"preset\":\"" << JsonEscape(p) << "\"}";
    impl_->EnqueueEvent("demo_feature_try", d.str());
}

void DemoAnalytics::RecordFrameSample(double processMs, int activeModulesCount) {
    std::string dataJson;
    auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(impl_->perfMutex);
        if (impl_->perfReportsSent >= 2) return;
        if (impl_->perfReportsSent == 1 && !impl_->perfHeavyTriggered) return;
        if (!impl_->perfWindowActive) {
            impl_->perfWindowActive = true;
            impl_->perfWindowStart = now;
            impl_->perfFrameCount = 1;
            impl_->perfFrameMsSum = processMs > 0.0 ? processMs : 0.0;
            return;
        }
        impl_->perfFrameCount += 1;
        impl_->perfFrameMsSum += (processMs > 0.0 ? processMs : 0.0);
        double elapsed = std::chrono::duration<double>(now - impl_->perfWindowStart).count();
        if (elapsed < kPerfWindowSec || impl_->perfFrameCount < 10) return;

        double fps = impl_->perfFrameCount / (elapsed > 0.001 ? elapsed : 0.001);
        double avgMs = impl_->perfFrameMsSum / impl_->perfFrameCount;
        impl_->perfReportsSent += 1;
        impl_->perfWindowActive = false;
        impl_->perfFrameCount = 0;
        impl_->perfFrameMsSum = 0.0;

        std::ostringstream d;
        d << "{\"platform\":\"" << kPlatform << "\","
          << "\"fps_bucket\":\"" << FpsBucket(fps) << "\","
          << "\"frame_ms_bucket\":\"" << FrameMsBucket(avgMs) << "\","
          << "\"active_modules_count\":" << std::max(0, activeModulesCount) << "}";
        dataJson = d.str();
    }
    if (!dataJson.empty()) {
        impl_->EnqueueEvent("demo_perf_bucket", dataJson);
    }
}

void DemoAnalytics::TrackSessionDepth() {
    size_t count = 0;
    {
        std::lock_guard<std::mutex> lock(impl_->stateMutex);
        if (impl_->depthReported) return;
        impl_->depthReported = true;
        count = impl_->triedModules.size();
    }
    long long staySec = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - impl_->sessionStart).count();
    std::ostringstream d;
    d << "{\"platform\":\"" << kPlatform << "\","
      << "\"modules_tried_count\":" << count << ","
      << "\"stay_bucket\":\"" << StayBucket(staySec) << "\"}";
    impl_->EnqueueEvent("demo_session_depth", d.str());
}

void DemoAnalytics::TrackCtaClick(const char* target) {
    std::string t = (target && *target) ? target : "trial";
    std::ostringstream d;
    d << "{\"platform\":\"" << kPlatform << "\","
      << "\"target\":\"" << JsonEscape(t) << "\"}";
    impl_->EnqueueEvent("demo_cta_click", d.str());
}

std::wstring DemoAnalytics::CtaUrl(const char* target) const {
    std::wstring utm = std::wstring(L"utm_source=demo_app&utm_medium=windows&utm_campaign=") + kUtmCampaignW;
    std::string t = target ? target : "";
    if (t == "trial") return L"https://www.snapbeauty.cn/trial.html?" + utm;
    if (t == "api_docs") return L"https://www.snapbeauty.cn/api.html?" + utm;
    if (t == "pricing") return L"https://www.snapbeauty.cn/?" + utm + L"#pricing";
    return L"https://www.snapbeauty.cn/?contact=trial&" + utm;
}

void DemoAnalytics::OpenCta(HWND owner, const char* target) {
    TrackCtaClick(target);
    std::wstring url = CtaUrl(target);
    ShellExecuteW(owner, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void DemoAnalytics::ShowAboutDialog(HWND owner) {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    static bool registered = false;
    const wchar_t* clsName = L"SnapBeautyAboutDialog";
    if (!registered) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = AboutWndProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = clsName;
        if (RegisterClassW(&wc)) registered = true;
    }

    AboutDialogState st;
    st.analytics = this;
    st.owner = owner;

    RECT ownerRect = {100, 100, 900, 600};
    if (owner) GetWindowRect(owner, &ownerRect);
    int w = 440, h = 250;
    int x = ownerRect.left + ((ownerRect.right - ownerRect.left) - w) / 2;
    int y = ownerRect.top + ((ownerRect.bottom - ownerRect.top) - h) / 2;

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, clsName,
        L"SnapBeauty \u5173\u4e8e\u4e0e\u9690\u79c1\u8bbe\u7f6e",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
        x, y, w, h, owner, nullptr, inst, &st);
    if (!dlg) return;

    HFONT font = reinterpret_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    auto applyFont = [font](HWND ctrl) {
        if (ctrl) SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    };

    HWND notice = CreateWindowW(L"STATIC", PrivacyNotice(),
        WS_CHILD | WS_VISIBLE, 18, 16, 392, 54, dlg, nullptr, inst, nullptr);
    applyFont(notice);

    HWND chk = CreateWindowW(L"BUTTON",
        L"\u5141\u8bb8\u533f\u540d\u529f\u80fd\u4e0e\u5e27\u7387\u7edf\u8ba1",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
        18, 78, 360, 24, dlg, reinterpret_cast<HMENU>((INT_PTR)kCtrlCheckbox), inst, nullptr);
    applyFont(chk);
    SendMessageW(chk, BM_SETCHECK, IsEnabled() ? BST_CHECKED : BST_UNCHECKED, 0);

    HWND bTrial = CreateWindowW(L"BUTTON", L"15 \u5929\u5168\u529f\u80fd\u8bd5\u7528 \u2197",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 18, 118, 126, 30, dlg,
        reinterpret_cast<HMENU>((INT_PTR)kCtrlTrial), inst, nullptr);
    HWND bDocs = CreateWindowW(L"BUTTON", L"\u4e94\u7aef\u63a5\u5165\u6587\u6863 \u2197",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 152, 118, 126, 30, dlg,
        reinterpret_cast<HMENU>((INT_PTR)kCtrlDocs), inst, nullptr);
    HWND bChat = CreateWindowW(L"BUTTON", L"\u5728\u7ebf\u54a8\u8be2 \u2197",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 286, 118, 124, 30, dlg,
        reinterpret_cast<HMENU>((INT_PTR)kCtrlChat), inst, nullptr);
    HWND bClose = CreateWindowW(L"BUTTON", L"\u5173\u95ed",
        WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 326, 166, 84, 30, dlg,
        reinterpret_cast<HMENU>((INT_PTR)kCtrlClose), inst, nullptr);
    applyFont(bTrial); applyFont(bDocs); applyFont(bChat); applyFont(bClose);

    if (owner) EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);

    MSG msg;
    while (!st.closed && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (owner) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
}

void DemoAnalytics::Shutdown(DWORD maxWaitMs) {
    if (!impl_->workerStarted) return;
    auto ws = impl_->workerState;
    {
        std::lock_guard<std::mutex> lock(ws->mutex);
        ws->stop = true;
        // Keep only the latest queued event (e.g. demo_session_depth) to avoid draining stale backlog on exit.
        while (ws->pending.size() > 1) {
            ws->pending.pop_front();
        }
    }
    ws->cv.notify_all();

    bool done = false;
    {
        std::unique_lock<std::mutex> lock(ws->mutex);
        if (maxWaitMs == 0) {
            done = ws->finished;
        } else {
            done = ws->doneCv.wait_for(
                lock,
                std::chrono::milliseconds(maxWaitMs),
                [&ws]() { return ws->finished; });
        }
    }

    if (impl_->worker.joinable()) {
        if (done) {
            impl_->worker.join();
        } else {
            // Worker owns a shared_ptr<WorkerState> and never touches Impl*, so detaching is memory-safe.
            impl_->worker.detach();
        }
    }
    impl_->workerStarted = false;
}
