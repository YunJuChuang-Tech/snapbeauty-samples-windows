#pragma once

#include <windows.h>
#include <string>

// Lightweight, zero-third-party-SDK, privacy-compliant Umami telemetry strictly for the official
// SnapBeauty Windows Demo / Sample App shell. Never ship inside snapbeauty.dll.
class DemoAnalytics {
public:
    static DemoAnalytics& Instance();
    static const wchar_t* PrivacyNotice();

    bool IsEnabled() const;
    void SetEnabled(bool enabled);
    void SetForceUploadForTesting(bool enabled);

    void TrackAppLaunch();
    void TrackCameraReady(const char* status, const char* errorCode, int width, int height);
    void TrackFeatureTry(const char* module, const char* preset = "default");
    void RecordFrameSample(double processMs, int activeModulesCount);
    void TrackSessionDepth();
    void TrackCtaClick(const char* target);

    std::wstring CtaUrl(const char* target) const;
    void OpenCta(HWND owner, const char* target);
    void ShowAboutDialog(HWND owner);

    // Non-blocking or short-timeout shutdown before process exit.
    void Shutdown(DWORD maxWaitMs = 1200);

private:
    DemoAnalytics();
    ~DemoAnalytics();
    DemoAnalytics(const DemoAnalytics&) = delete;
    DemoAnalytics& operator=(const DemoAnalytics&) = delete;

    struct Impl;
    Impl* impl_;
};
