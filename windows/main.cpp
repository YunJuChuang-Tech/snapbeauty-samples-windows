#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../examples/sample_license.h"
#include "demo_analytics.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <urlmon.h>
#include <wrl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
using Microsoft::WRL::ClassicCom;

constexpr DWORD cameraStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
constexpr DWORD allStreams = static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS);

static const float lipColors[6][4] = {{0,0,0,0}, {.425f,.135f,.130f,.780f}, {.495f,.088f,.075f,.850f},
    {.455f,.120f,.106f,.820f}, {.515f,.118f,.088f,.840f}, {.415f,.012f,.032f,.900f}};
static const wchar_t* lipNames[6] = {L"Off", L"Coral", L"Grapefruit", L"Rosewood", L"Tangerine", L"Vintage"};
static const char* kBlushIds[7] = {nullptr, "peach", "apricot", "rose", "berry", "sunburn", "tipsy"};
static const wchar_t* kBlushNames[7] = {L"Off", L"Peach", L"Apricot", L"Rose", L"Berry", L"Sunburn", L"Tipsy"};
static const char* kBrowIds[7] = {nullptr, "natural", "soft", "wild", "arch", "fine", "bold"};
static const wchar_t* kBrowNames[7] = {L"Off", L"Natural", L"Soft", L"Wild", L"Arch", L"Fine", L"Bold"};
static const char* kEyePresetIds[6] = {"daily", "sweet", "smoky", "glam", "cool", "forest"};
static const char* kLensIds[6] = {"amber_brown", "milk_tea", "mist_gray", "hazel_gold", "ocean_blue", "olive_green"};
static const wchar_t* kEyeNames[13] = {
    L"Off", L"Daily", L"Sweet", L"Smoky", L"Glam", L"Cool", L"Forest",
    L"Lens:Amber", L"Lens:MilkTea", L"Lens:MistGray", L"Lens:Hazel", L"Lens:Ocean", L"Lens:Olive"};
static const wchar_t* kLowLightNames[4] = {L"Off", L"Auto", L"Night", L"Backlit"};
static const wchar_t* kStudioNames[4] = {L"Off", L"Key", L"Cool", L"Pop"};
static const wchar_t* kChromaNames[3] = {L"Off", L"Green", L"Blue"};

struct AvatarSpec {
    std::string id;
    std::wstring name;
    std::string url;
    std::string sha256;
};

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static std::string ExtractJsonString(const std::string& obj, const char* key) {
    std::string needle = std::string("\"") + key + "\"";
    size_t pos = obj.find(needle);
    if (pos == std::string::npos) return {};
    pos = obj.find(':', pos + needle.size());
    if (pos == std::string::npos) return {};
    pos = obj.find('"', pos + 1);
    if (pos == std::string::npos) return {};
    size_t end = obj.find('"', pos + 1);
    if (end == std::string::npos) return {};
    return obj.substr(pos + 1, end - pos - 1);
}

static void LoadAvatarManifest(const std::filesystem::path& manifestPath,
                               AvatarSpec& modelSpec, std::vector<AvatarSpec>& avatars) {
    avatars.clear();
    avatars.push_back({"", L"Off", "", ""});
    std::ifstream in(manifestPath, std::ios::binary);
    if (!in) return;
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    size_t modelPos = text.find("\"model\"");
    if (modelPos != std::string::npos) {
        size_t ob = text.find('{', modelPos);
        size_t cb = ob != std::string::npos ? text.find('}', ob) : std::string::npos;
        if (ob != std::string::npos && cb != std::string::npos) {
            std::string block = text.substr(ob, cb - ob + 1);
            modelSpec.id = ExtractJsonString(block, "id");
            modelSpec.url = ExtractJsonString(block, "bundleUrl");
            modelSpec.sha256 = ExtractJsonString(block, "bundleSha256");
        }
    }
    size_t arrPos = text.find("\"avatars\"");
    if (arrPos == std::string::npos) return;
    size_t pos = text.find('[', arrPos);
    if (pos == std::string::npos) return;
    while ((pos = text.find('{', pos)) != std::string::npos) {
        size_t end = text.find('}', pos);
        if (end == std::string::npos) break;
        std::string block = text.substr(pos, end - pos + 1);
        std::string id = ExtractJsonString(block, "id");
        std::string name = ExtractJsonString(block, "name");
        std::string url = ExtractJsonString(block, "archiveUrl");
        std::string sha = ExtractJsonString(block, "archiveSha256");
        if (!id.empty() && !url.empty()) {
            avatars.push_back({id, Utf8ToWide(name.empty() ? id : name), url, sha});
        }
        pos = end + 1;
    }
}

static std::filesystem::path AvatarCacheDir() {
    wchar_t base[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    std::filesystem::path root = (n > 0 && n < MAX_PATH) ? std::filesystem::path(base) : std::filesystem::temp_directory_path();
    std::filesystem::path dir = root / L"SnapBeautySamples" / L"avatar";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

static std::string EnsureAvatarCached(const AvatarSpec& spec) {
    if (spec.url.empty()) return {};
    std::string rev = spec.sha256.size() >= 12 ? spec.sha256.substr(0, 12) : "v1";
    std::filesystem::path target = AvatarCacheDir() / Utf8ToWide(spec.id + "_" + rev + ".bundle");
    std::error_code ec;
    if (std::filesystem::is_regular_file(target, ec) && std::filesystem::file_size(target, ec) > 0) {
        return target.u8string();
    }
    std::filesystem::path part = target;
    part += L".part";
    std::wstring wUrl = Utf8ToWide(spec.url);
    HRESULT hr = URLDownloadToFileW(nullptr, wUrl.c_str(), part.c_str(), 0, nullptr);
    if (FAILED(hr) || !std::filesystem::is_regular_file(part, ec) || std::filesystem::file_size(part, ec) == 0) {
        std::filesystem::remove(part, ec);
        return {};
    }
    std::filesystem::rename(part, target, ec);
    if (ec) {
        std::filesystem::remove(target, ec);
        std::filesystem::rename(part, target, ec);
    }
    return std::filesystem::is_regular_file(target, ec) ? target.u8string() : std::string{};
}

struct Preview {
    std::mutex mutex;
    std::condition_variable ready;
    bool closing = false;
    bool received = false;
    bool useMakeup = false;
    bool makeupAvailable = false;
    bool malePreset = false;
    bool showOriginal = false;
    bool panelVisible = true;
    int lipstick = 0;
    int lipStrength[6] = {60, 60, 60, 60, 60, 60};
    int blush = 1;
    int brow = 0;
    int eye = 0;
    int lowLight = 0;
    int bgBlur = 0;
    int studio = 0;
    int chroma = 0;
    int avatar = 0;
    xm_avatar_mode avatarMode = XM_AVATAR_HEAD_OVERLAY;
    AvatarSpec blendshapeModel;
    std::vector<AvatarSpec> avatars = {{"", L"Off", "", ""}};
    std::string activeAvatarPath;
    std::string activeBlendshapePath;
    bool avatarDownloading = false;
    uint64_t avatarVersion = 0;
    RECT femaleRect = {}, maleRect = {}, aboutRect = {}, compareRect = {}, toggleRect = {};
    HRESULT captureStatus = S_OK;
    DWORD captureFlags = 0;
    ComPtr<IMFSample> sample;
    std::vector<uint8_t> pixels;
    int width = 0;
    int height = 0;
    const wchar_t* message = L"Opening camera...";
};

class ReaderCallback : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IMFSourceReaderCallback> {
public:
    explicit ReaderCallback(Preview& preview) : preview_(preview) {}

    STDMETHODIMP OnReadSample(HRESULT status, DWORD, DWORD flags, LONGLONG, IMFSample* sample) override {
        {
            std::lock_guard<std::mutex> lock(preview_.mutex);
            preview_.sample = sample;
            preview_.captureStatus = status;
            preview_.captureFlags = flags;
            preview_.received = true;
        }
        preview_.ready.notify_one();
        return S_OK;
    }
    STDMETHODIMP OnFlush(DWORD) override { return S_OK; }
    STDMETHODIMP OnEvent(DWORD, IMFMediaEvent*) override { return S_OK; }

private:
    Preview& preview_;
};

static HRESULT OpenCamera(IMFSourceReaderCallback* callback, IMFMediaSource** source, IMFSourceReader** reader) {
    ComPtr<IMFAttributes> attributes;
    HRESULT hr = MFCreateAttributes(&attributes, 1);
    if (SUCCEEDED(hr)) hr = attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                                               MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    if (FAILED(hr)) return hr;
    IMFActivate** devices = nullptr;
    UINT32 count = 0;
    hr = MFEnumDeviceSources(attributes.Get(), &devices, &count);
    if (SUCCEEDED(hr)) {
        hr = count ? devices[0]->ActivateObject(IID_PPV_ARGS(source)) : MF_E_NOT_FOUND;
    }
    for (UINT32 i = 0; i < count; ++i) devices[i]->Release();
    CoTaskMemFree(devices);
    if (FAILED(hr)) return hr;

    attributes.Reset();
    hr = MFCreateAttributes(&attributes, 2);
    if (SUCCEEDED(hr)) hr = attributes->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, callback);
    if (SUCCEEDED(hr)) hr = attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromMediaSource(*source, attributes.Get(), reader);
    if (FAILED(hr)) return hr;

    ComPtr<IMFMediaType> type;
    hr = MFCreateMediaType(&type);
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (SUCCEEDED(hr)) hr = (*reader)->SetStreamSelection(allStreams, FALSE);
    if (SUCCEEDED(hr)) hr = (*reader)->SetStreamSelection(cameraStream, TRUE);
    if (SUCCEEDED(hr)) hr = (*reader)->SetCurrentMediaType(cameraStream, nullptr, type.Get());
    return hr;
}

static bool CopyPixels(IMFSample* sample, int width, int height, LONG defaultStride, std::vector<uint8_t>& pixels) {
    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) return false;
    ComPtr<IMF2DBuffer> twoDimensional;
    BYTE* top = nullptr;
    LONG pitch = defaultStride;
    bool locked2D = SUCCEEDED(buffer.As(&twoDimensional)) && SUCCEEDED(twoDimensional->Lock2D(&top, &pitch));
    DWORD length = 0;
    if (!locked2D && FAILED(buffer->Lock(&top, nullptr, &length))) return false;

    int64_t absolutePitch = pitch < 0 ? -(int64_t)pitch : pitch;
    int64_t requiredBytes = absolutePitch * (height - 1) + width * 4;
    bool valid = top && absolutePitch >= width * 4 && (locked2D || requiredBytes <= length);
    if (valid) {
        if (!locked2D && pitch < 0) top += absolutePitch * (height - 1);
        pixels.resize((size_t)width * height * 4);
        for (int y = 0; y < height; ++y) {
            uint8_t* row = pixels.data() + (size_t)y * width * 4;
            std::memcpy(row, top + (ptrdiff_t)y * pitch, (size_t)width * 4);
            for (int x = 0; x < width; ++x) row[x * 4 + 3] = 255;
        }
    }
    if (locked2D) twoDimensional->Unlock2D();
    else buffer->Unlock();
    return valid;
}

static bool SetParameters(xm_desktop_engine* engine, bool malePreset, bool makeup, int lipstick, int strength) {
    float values[XM_PARAM_COUNT];
    xm_params_neutral(values); // Neutral start: zero-filling would push the twelve bidirectional face controls (neutral 0.5) to one extreme.
    if (malePreset) {
        values[XM_PARAM_SMOOTHING] = 3.9f;
        values[XM_PARAM_BRIGHTENING] = 0.35f;
        values[XM_PARAM_ROSINESS] = 0.12f;
        values[XM_PARAM_SHAPE_FACE_SLIMMING] = 0.24f;
        values[XM_PARAM_SHAPE_FACE_V_TAPER] = 0.16f;
        values[XM_PARAM_SHAPE_FACE_SHRINKING] = 0.15f;
        values[XM_PARAM_SHAPE_CHIN_LENGTH] = 0.50f;
        values[XM_PARAM_SHAPE_EYE_SCALE] = 0.18f;
        values[XM_PARAM_SHAPE_NOSE_WIDTH] = 0.14f;
        values[XM_PARAM_SKIN_SHARPNESS] = 0.22f;
        values[XM_PARAM_SKIN_TEXTURE] = 0.06f;
        values[XM_PARAM_SKIN_BLEMISH_REMOVAL] = 0.48f;
        values[XM_PARAM_SKIN_EYE_BRIGHTENING] = 0.28f;
        values[XM_PARAM_SKIN_UNDEREYE_BAGS] = 0.55f;
        values[XM_PARAM_SKIN_SMILE_LINES] = 0.35f;
        values[XM_PARAM_SKIN_FACE_CONTOUR] = 0.18f;
#if XM_PARAM_COUNT >= 46
        values[XM_PARAM_SKIN_AEGYO_SAL] = 0.40f;
#endif
    } else {
        values[XM_PARAM_SMOOTHING] = 3.9f;
        values[XM_PARAM_BRIGHTENING] = 0.35f;
        values[XM_PARAM_ROSINESS] = 0.10f;
        values[XM_PARAM_SHAPE_FACE_SLIMMING] = 0.28f;
        values[XM_PARAM_SHAPE_FACE_V_TAPER] = 0.22f;
        values[XM_PARAM_SHAPE_FACE_SHRINKING] = 0.15f;
        values[XM_PARAM_SHAPE_CHEEKBONE_WIDTH] = 0.15f;
        values[XM_PARAM_SHAPE_JAW_WIDTH] = 0.18f;
        values[XM_PARAM_SHAPE_EYE_SCALE] = 0.18f;
        values[XM_PARAM_SHAPE_EYE_ROUNDNESS] = 0.10f;
        values[XM_PARAM_SHAPE_NOSE_WIDTH] = 0.14f;
        values[XM_PARAM_SKIN_SHARPNESS] = 0.40f;
        values[XM_PARAM_SKIN_TEXTURE] = 0.12f;
        values[XM_PARAM_SKIN_BLEMISH_REMOVAL] = 0.38f;
        values[XM_PARAM_SKIN_EYE_BRIGHTENING] = 0.28f;
        values[XM_PARAM_SKIN_UNDEREYE_BAGS] = 0.45f;
        values[XM_PARAM_SKIN_SMILE_LINES] = 0.35f;
        values[XM_PARAM_SKIN_FACE_CONTOUR] = 0.28f;
#if XM_PARAM_COUNT >= 46
        values[XM_PARAM_SKIN_AEGYO_SAL] = 0.90f;
#endif
    }
    values[XM_PARAM_MAKEUP_INTENSITY] = makeup ? 0.6f : 0.0f;
    values[XM_PARAM_FILTER_INTENSITY] = makeup ? 0.6f : 0.0f;
    values[XM_PARAM_LIPSTICK_R] = lipColors[lipstick][0];
    values[XM_PARAM_LIPSTICK_G] = lipColors[lipstick][1];
    values[XM_PARAM_LIPSTICK_B] = lipColors[lipstick][2];
    values[XM_PARAM_LIPSTICK_A] = lipColors[lipstick][3];
    values[XM_PARAM_LIPSTICK_STRENGTH] = lipstick ? strength / 100.0f : 0.0f;
    xm_params params = {sizeof(params), values, XM_PARAM_COUNT, makeup ? "dawn" : nullptr, makeup ? "warm2" : nullptr};
    return xm_desktop_engine_set_params(engine, &params) == XM_OK;
}

static void ApplyExtraEffects(xm_desktop_engine* engine, bool malePreset, int blush, int brow, int eye,
                              int lowLight, int bgBlur, int studio, int chroma) {
    if (!engine) return;
    if (blush > 0 && blush < 7) xm_desktop_engine_set_blush(engine, kBlushIds[blush], !malePreset && blush == 1 ? 0.70f : 0.65f);
    else xm_desktop_engine_set_blush(engine, nullptr, 0.0f);

    if (brow > 0 && brow < 7) xm_desktop_engine_set_eyebrow(engine, kBrowIds[brow], 0.65f);
    else xm_desktop_engine_set_eyebrow(engine, nullptr, 0.0f);

    xm_eye_makeup em;
    if (eye >= 1 && eye <= 6) xm_eye_makeup_preset(&em, kEyePresetIds[eye - 1], 0.70f);
    else if (eye >= 7 && eye <= 12) xm_eye_makeup_lens_only(&em, kLensIds[eye - 7], 0.75f);
    else xm_eye_makeup_off(&em);
    xm_desktop_engine_set_eye_makeup(engine, &em);

    xm_low_light ll;
    if (lowLight == 1) xm_low_light_auto(&ll);
    else if (lowLight == 2) xm_low_light_night(&ll);
    else if (lowLight == 3) xm_low_light_backlit(&ll);
    else xm_low_light_off(&ll);
    xm_desktop_engine_set_low_light(engine, &ll);

    if (bgBlur == 1) xm_desktop_engine_set_virtual_background_blur(engine, 0.72f);
    else xm_desktop_engine_clear_virtual_background(engine);

    xm_studio_lighting sl;
    xm_studio_lighting_off(&sl);
    if (studio == 1) {
        sl.bg_dim = 0.45f; sl.bg_desaturate = 0.18f; sl.fg_lift = 0.22f; sl.rim_light = 0.45f;
    } else if (studio == 2) {
        sl.bg_dim = 0.35f; sl.bg_desaturate = 0.30f; sl.bg_warmth = -0.55f;
        sl.fg_lift = 0.18f; sl.rim_light = 0.55f; sl.rim_angle_deg = 25.0f;
        sl.rim_color_r = 1.0f; sl.rim_color_g = 0.88f; sl.rim_color_b = 0.70f;
    } else if (studio == 3) {
        sl.bg_dim = 0.25f; sl.bg_desaturate = 0.95f; sl.fg_lift = 0.12f;
        sl.rim_light = 0.30f; sl.rim_angle_deg = 45.0f;
        sl.rim_color_r = 1.0f; sl.rim_color_g = 0.95f; sl.rim_color_b = 0.88f;
    }
    xm_desktop_engine_set_studio_lighting(engine, &sl);

    xm_chroma_key ck;
    if (chroma == 1) xm_chroma_key_green_screen(&ck);
    else if (chroma == 2) xm_chroma_key_blue_screen(&ck);
    else xm_chroma_key_off(&ck);
    xm_desktop_engine_set_chroma_key(engine, &ck);
}

static void ApplyGenderPreset(Preview& preview, bool male) {
    preview.malePreset = male;
    if (male) {
        preview.useMakeup = false;
        preview.lipstick = 1;
        preview.lipStrength[1] = 26;
    } else {
        preview.useMakeup = preview.makeupAvailable;
        preview.lipstick = 0;
    }
    preview.blush = male ? 0 : 1;
    preview.brow = 0;
    preview.eye = 0;
    preview.lowLight = 0;
    preview.bgBlur = 0;
    preview.studio = 0;
    preview.chroma = 0;
    preview.avatar = 0;
    preview.avatarMode = XM_AVATAR_HEAD_OVERLAY;
    preview.activeAvatarPath.clear();
    preview.avatarDownloading = false;
    ++preview.avatarVersion;
}

static void RequestAvatarLoad(Preview& preview) {
    if (preview.avatar <= 0 || (size_t)preview.avatar >= preview.avatars.size()) {
        preview.activeAvatarPath.clear();
        preview.avatarDownloading = false;
        ++preview.avatarVersion;
        return;
    }
    AvatarSpec spec = preview.avatars[(size_t)preview.avatar];
    AvatarSpec modelSpec = preview.blendshapeModel;
    uint64_t ticket = ++preview.avatarVersion;
    preview.avatarDownloading = true;
    std::thread([&preview, spec, modelSpec, ticket]() {
        std::string modelPath = EnsureAvatarCached(modelSpec);
        std::string packPath = EnsureAvatarCached(spec);
        std::lock_guard<std::mutex> lock(preview.mutex);
        if (preview.closing || preview.avatarVersion != ticket) return;
        preview.avatarDownloading = false;
        if (!modelPath.empty()) preview.activeBlendshapePath = modelPath;
        preview.activeAvatarPath = packPath;
    }).detach();
}

static void ShowStatus(Preview& preview, const wchar_t* message) {
    std::lock_guard<std::mutex> lock(preview.mutex);
    preview.message = message;
}

static void CaptureFrames(Preview& preview, IMFSourceReader* reader, xm_desktop_engine* engine) {
    bool makeup = preview.useMakeup;
    bool malePreset = preview.malePreset;
    int lipstick = preview.lipstick, strength = preview.lipStrength[lipstick];
    int blush = preview.blush, brow = preview.brow, eye = preview.eye;
    int lowLight = preview.lowLight, bgBlur = preview.bgBlur, studio = preview.studio, chroma = preview.chroma;
    std::string appliedAvatarPath, appliedBlendshapePath;
    xm_avatar_mode appliedAvatarMode = XM_AVATAR_OFF;
    bool sdkReady = engine && SetParameters(engine, malePreset, makeup, lipstick, strength);
    if (sdkReady) ApplyExtraEffects(engine, malePreset, blush, brow, eye, lowLight, bgBlur, studio, chroma);
    ShowStatus(preview, sdkReady ? L"Camera preview" : L"Camera preview | SDK unavailable");
    std::vector<uint8_t> input, output;
    for (;;) {
        if (FAILED(reader->ReadSample(cameraStream, 0, nullptr, nullptr, nullptr, nullptr))) break;
        ComPtr<IMFSample> sample;
        bool requestedMakeup, requestedMale, showOriginal;
        int requestedLipstick, requestedStrength;
        int reqBlush, reqBrow, reqEye, reqLowLight, reqBgBlur, reqStudio, reqChroma;
        std::string reqAvatarPath, reqBlendshapePath;
        xm_avatar_mode reqAvatarMode = XM_AVATAR_HEAD_OVERLAY;
        {
            std::unique_lock<std::mutex> lock(preview.mutex);
            preview.ready.wait(lock, [&] { return preview.received || preview.closing; });
            if (preview.closing) return;
            if (FAILED(preview.captureStatus) ||
                (preview.captureFlags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM))) break;
            sample = std::move(preview.sample);
            preview.received = false;
            requestedMakeup = preview.useMakeup;
            requestedMale = preview.malePreset;
            showOriginal = preview.showOriginal;
            requestedLipstick = preview.lipstick; requestedStrength = preview.lipStrength[requestedLipstick];
            reqBlush = preview.blush; reqBrow = preview.brow; reqEye = preview.eye;
            reqLowLight = preview.lowLight; reqBgBlur = preview.bgBlur; reqStudio = preview.studio; reqChroma = preview.chroma;
            reqAvatarPath = preview.activeAvatarPath; reqBlendshapePath = preview.activeBlendshapePath;
            reqAvatarMode = preview.avatarMode;
        }
        if (!sample) continue;

        ComPtr<IMFMediaType> type;
        UINT32 width = 0, height = 0, stride = 0;
        if (FAILED(reader->GetCurrentMediaType(cameraStream, &type)) ||
            FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height)) ||
            width < 1 || height < 1 || width > 4096 || height > 4096) break;
        LONG pitch = 0;
        if (SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride))) pitch = (LONG)stride;
        else if (FAILED(MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1, width, &pitch))) break;
        if (!CopyPixels(sample.Get(), (int)width, (int)height, pitch, input)) break;

        const bool genderChanged = malePreset != requestedMale;
        if (engine && (genderChanged || makeup != requestedMakeup || lipstick != requestedLipstick || strength != requestedStrength)) {
            malePreset = requestedMale; makeup = requestedMakeup;
            lipstick = requestedLipstick; strength = requestedStrength;
            sdkReady = SetParameters(engine, malePreset, makeup, lipstick, strength);
        }
        if (engine && (genderChanged || blush != reqBlush || brow != reqBrow || eye != reqEye ||
                       lowLight != reqLowLight || bgBlur != reqBgBlur || studio != reqStudio || chroma != reqChroma)) {
            blush = reqBlush; brow = reqBrow; eye = reqEye;
            lowLight = reqLowLight; bgBlur = reqBgBlur; studio = reqStudio; chroma = reqChroma;
            ApplyExtraEffects(engine, malePreset, blush, brow, eye, lowLight, bgBlur, studio, chroma);
        }
        if (engine && !reqBlendshapePath.empty() && reqBlendshapePath != appliedBlendshapePath) {
            appliedBlendshapePath = reqBlendshapePath;
            xm_desktop_engine_set_blendshape_model_path(engine, appliedBlendshapePath.c_str());
        }
        xm_avatar_mode desiredAvatarMode = reqAvatarPath.empty() ? XM_AVATAR_OFF : reqAvatarMode;
        if (engine && (reqAvatarPath != appliedAvatarPath || desiredAvatarMode != appliedAvatarMode)) {
            appliedAvatarPath = reqAvatarPath;
            appliedAvatarMode = desiredAvatarMode;
            if (!appliedAvatarPath.empty() && appliedAvatarMode != XM_AVATAR_OFF) {
                xm_desktop_engine_set_avatar_asset(engine, appliedAvatarPath.c_str(), appliedAvatarMode);
            } else {
                xm_desktop_engine_clear_avatar(engine);
            }
        }
        output.resize(input.size());
        auto t0 = std::chrono::steady_clock::now();
        int64_t timestamp = std::chrono::duration_cast<std::chrono::nanoseconds>(
            t0.time_since_epoch()).count();
        xm_desktop_frame frame = {sizeof(frame), input.data(), (int)width, (int)height, (int)width * 4,
                                  XM_PIXEL_BGRA8, timestamp, output.data(), (int)width * 4};
        bool processed = !showOriginal && sdkReady && xm_desktop_process(engine, &frame, nullptr) == XM_OK;
        double procMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        int activeMods = 3; // skin_beauty + face_reshape + retouch defaults
        if (makeup || lipstick > 0 || blush > 0 || brow > 0 || eye > 0) activeMods += 1;
        if (bgBlur > 0 || chroma > 0) activeMods += 1;
        if (!appliedAvatarPath.empty()) activeMods += 1;
        DemoAnalytics::Instance().TrackCameraReady("ok", "none", (int)width, (int)height);
        DemoAnalytics::Instance().RecordFrameSample(procMs, activeMods);
        {
            std::lock_guard<std::mutex> lock(preview.mutex);
            preview.pixels.swap(processed ? output : input);
            preview.width = (int)width;
            preview.height = (int)height;
        }
    }
    ShowStatus(preview, L"Camera capture stopped.");
}

static void RunCamera(Preview& preview) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        ShowStatus(preview, L"Cannot initialize COM.");
        return;
    }
    if (FAILED(MFStartup(MF_VERSION))) {
        ShowStatus(preview, L"Cannot start Media Foundation.");
        CoUninitialize();
        return;
    }

    wchar_t assetPath[32768], appId[1024];
    DWORD pathLength = GetEnvironmentVariableW(L"SNAPBEAUTY_ASSETS", assetPath, 32768);
    DWORD idLength = GetEnvironmentVariableW(L"SNAPBEAUTY_APP_ID", appId, 1024);
    char assets[32768], identity[1024];
    xm_desktop_engine* engine = nullptr;
    if (pathLength && pathLength < 32768 && idLength < 1024 &&
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, assetPath, -1, assets, sizeof(assets), nullptr, nullptr) &&
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                            idLength ? appId : L"ai.snapbeauty.samples.windows", -1,
                            identity, sizeof(identity), nullptr, nullptr) && initialize_license(identity)) {
        xm_desktop_options options = {sizeof(options), assets};
        if (xm_desktop_engine_create(&options, &engine) != XM_OK) {
            fprintf(stderr, "Engine creation failed: %s\n", xm_desktop_last_error(nullptr));
        } else {
            xm_desktop_engine_set_max_faces(engine, 2);
            std::string handBundle = std::string(assets) + "\\hand\\snapbeauty_hand.bundle";
            if (GetFileAttributesA(handBundle.c_str()) != INVALID_FILE_ATTRIBUTES) {
                xm_desktop_engine_set_hand_bundle(engine, handBundle.c_str());
            }
        }
    } else {
        fprintf(stderr, "Check SNAPBEAUTY_ASSETS, SNAPBEAUTY_APP_ID and SNAPBEAUTY_LICENSE_FILE.\n");
    }
    {
        std::error_code error;
        std::lock_guard<std::mutex> lock(preview.mutex);
        preview.makeupAvailable = engine && std::filesystem::is_regular_file(
            std::filesystem::path(assetPath) / L"makeup/lip/lip_01.json", error);
        preview.useMakeup = preview.makeupAvailable;
        LoadAvatarManifest(std::filesystem::path(assetPath) / L"avatar" / L"manifest.json",
                           preview.blendshapeModel, preview.avatars);
    }

    {
        auto callback = Make<ReaderCallback>(preview);
        ComPtr<IMFMediaSource> source;
        ComPtr<IMFSourceReader> reader;
        HRESULT hr = callback ? OpenCamera(callback.Get(), &source, &reader) : E_OUTOFMEMORY;
        if (SUCCEEDED(hr)) CaptureFrames(preview, reader.Get(), engine);
        else {
            fprintf(stderr, "Camera setup failed (0x%08lx).\n", (unsigned long)hr);
            if (hr == E_ACCESSDENIED) {
                DemoAnalytics::Instance().TrackCameraReady("permission_denied", "camera_permission_denied", 0, 0);
            } else {
                DemoAnalytics::Instance().TrackCameraReady("init_error", hr == MF_E_NOT_FOUND ? "no_camera_device" : "camera_open_failed", 0, 0);
            }
            ShowStatus(preview, hr == MF_E_NOT_FOUND ? L"No camera found." : L"Cannot open camera. Check Windows camera privacy settings.");
        }
        reader.Reset();
        if (source) source->Shutdown();
        std::lock_guard<std::mutex> lock(preview.mutex);
        preview.sample.Reset();
    }
    xm_desktop_engine_destroy(engine);
    xm_desktop_shutdown();
    MFShutdown();
    CoUninitialize();
}

static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM key, LPARAM data) {
    auto* preview = reinterpret_cast<Preview*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
    case WM_NCCREATE:
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)reinterpret_cast<CREATESTRUCTW*>(data)->lpCreateParams);
        return TRUE;
    case WM_CREATE:
        SetTimer(window, 1, 33, nullptr);
        return 0;
    case WM_TIMER:
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_KEYDOWN:
        if (!(data & (1LL << 30))) {
            if (key == 'I' || key == VK_F1) {
                DemoAnalytics::Instance().ShowAboutDialog(window);
                return 0;
            }
            std::lock_guard<std::mutex> lock(preview->mutex);
            if (key == 'M' && preview->makeupAvailable) {
                preview->useMakeup = !preview->useMakeup;
                if (preview->useMakeup) DemoAnalytics::Instance().TrackFeatureTry("makeup", "dawn");
            }
            if (key == 'G') {
                ApplyGenderPreset(*preview, !preview->malePreset);
                DemoAnalytics::Instance().TrackFeatureTry("skin_beauty", preview->malePreset ? "male_preset" : "female_preset");
            }
            if (key == 'H') preview->panelVisible = !preview->panelVisible;
            if (key == 'B') {
                preview->blush = (preview->blush + 1) % 7;
                if (preview->blush > 0) DemoAnalytics::Instance().TrackFeatureTry("makeup", kBlushIds[preview->blush]);
            }
            if (key == 'E') {
                preview->brow = (preview->brow + 1) % 7;
                if (preview->brow > 0) DemoAnalytics::Instance().TrackFeatureTry("makeup", kBrowIds[preview->brow]);
            }
            if (key == 'Y') {
                preview->eye = (preview->eye + 1) % 13;
                if (preview->eye > 0) DemoAnalytics::Instance().TrackFeatureTry("makeup", preview->eye <= 6 ? kEyePresetIds[preview->eye - 1] : kLensIds[preview->eye - 7]);
            }
            if (key == 'L') {
                preview->lowLight = (preview->lowLight + 1) % 4;
                if (preview->lowLight > 0) DemoAnalytics::Instance().TrackFeatureTry("retouch", "lowlight");
            }
            if (key == 'V') {
                preview->bgBlur = (preview->bgBlur + 1) % 2;
                if (preview->bgBlur > 0) DemoAnalytics::Instance().TrackFeatureTry("segmentation", "blur");
            }
            if (key == 'S') {
                preview->studio = (preview->studio + 1) % 4;
                if (preview->studio > 0) DemoAnalytics::Instance().TrackFeatureTry("retouch", "studio");
            }
            if (key == 'C') {
                preview->chroma = (preview->chroma + 1) % 3;
                if (preview->chroma > 0) DemoAnalytics::Instance().TrackFeatureTry("segmentation", preview->chroma == 1 ? "chroma_green" : "chroma_blue");
            }
            if (key == 'A' && !preview->avatars.empty()) {
                preview->avatar = (preview->avatar + 1) % (int)preview->avatars.size();
                if (preview->avatar > 0) DemoAnalytics::Instance().TrackFeatureTry("avatar_3d", preview->avatars[(size_t)preview->avatar].id.c_str());
                RequestAvatarLoad(*preview);
            }
            if (key == 'T') {
                preview->avatarMode = preview->avatarMode == XM_AVATAR_HEAD_OVERLAY
                    ? XM_AVATAR_REPLACE_BG : XM_AVATAR_HEAD_OVERLAY;
            }
            if (key == VK_SPACE) preview->showOriginal = true;
            if (key >= '0' && key <= '5') {
                preview->lipstick = (int)(key - '0');
                if (preview->lipstick > 0) DemoAnalytics::Instance().TrackFeatureTry("makeup", "lipstick");
            }
            if (key == VK_UP && preview->lipstick) preview->lipStrength[preview->lipstick] = std::min(100, preview->lipStrength[preview->lipstick] + 5);
            if (key == VK_DOWN && preview->lipstick) preview->lipStrength[preview->lipstick] = std::max(0, preview->lipStrength[preview->lipstick] - 5);
        }
        return 0;
    case WM_KEYUP:
        if (key == VK_SPACE) {
            std::lock_guard<std::mutex> lock(preview->mutex);
            preview->showOriginal = false;
        }
        return 0;
    case WM_LBUTTONDOWN: {
        POINT pt = {(short)LOWORD(data), (short)HIWORD(data)};
        bool openAbout = false;
        {
            std::lock_guard<std::mutex> lock(preview->mutex);
            if (PtInRect(&preview->aboutRect, pt)) openAbout = true;
            else if (PtInRect(&preview->femaleRect, pt)) {
                ApplyGenderPreset(*preview, false);
                DemoAnalytics::Instance().TrackFeatureTry("skin_beauty", "female_preset");
            } else if (PtInRect(&preview->maleRect, pt)) {
                ApplyGenderPreset(*preview, true);
                DemoAnalytics::Instance().TrackFeatureTry("skin_beauty", "male_preset");
            } else if (PtInRect(&preview->compareRect, pt)) preview->showOriginal = true;
            else preview->panelVisible = !preview->panelVisible;
        }
        if (openAbout) DemoAnalytics::Instance().ShowAboutDialog(window);
        return 0;
    }
    case WM_LBUTTONUP: {
        std::lock_guard<std::mutex> lock(preview->mutex);
        preview->showOriginal = false;
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT paint;
        HDC dc = BeginPaint(window, &paint);
        RECT client;
        GetClientRect(window, &client);
        FillRect(dc, &client, (HBRUSH)GetStockObject(BLACK_BRUSH));
        SetBkMode(dc, TRANSPARENT);
        auto drawPill = [&](const RECT& r, COLORREF bg, COLORREF fg, const wchar_t* txt) {
            HBRUSH br = CreateSolidBrush(bg);
            HPEN pen = CreatePen(PS_SOLID, 1, bg);
            HGDIOBJ oldB = SelectObject(dc, br), oldP = SelectObject(dc, pen);
            RoundRect(dc, r.left, r.top, r.right, r.bottom, 16, 16);
            SelectObject(dc, oldB); SelectObject(dc, oldP);
            DeleteObject(br); DeleteObject(pen);
            SetTextColor(dc, fg);
            RECT tr = r;
            DrawTextW(dc, txt, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        };
        {
            std::lock_guard<std::mutex> lock(preview->mutex);
            if (!preview->pixels.empty() && client.right > 0 && client.bottom > 0) {
                int width = client.right, height = client.bottom;
                if (width * preview->height > height * preview->width) width = height * preview->width / preview->height;
                else height = width * preview->height / preview->width;
                BITMAPINFO bitmap = {};
                bitmap.bmiHeader.biSize = sizeof(bitmap.bmiHeader);
                bitmap.bmiHeader.biWidth = preview->width;
                bitmap.bmiHeader.biHeight = -preview->height;
                bitmap.bmiHeader.biPlanes = 1;
                bitmap.bmiHeader.biBitCount = 32;
                StretchDIBits(dc, (client.right - width) / 2, (client.bottom - height) / 2, width, height,
                              0, 0, preview->width, preview->height, preview->pixels.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY);
            }
            const COLORREF darkBg = RGB(20, 24, 21), accentBg = RGB(221, 255, 154), lightFg = RGB(242, 244, 236), darkFg = RGB(16, 19, 17);
            RECT statusR = {12, 12, 230, 38};
            drawPill(statusR, darkBg, lightFg, preview->showOriginal ? L"Showing Original" : preview->message);

            preview->maleRect = {client.right - 74, 12, client.right - 12, 38};
            preview->femaleRect = {client.right - 140, 12, client.right - 78, 38};
            preview->aboutRect = {client.right - 226, 12, client.right - 146, 38};
            drawPill(preview->aboutRect, darkBg, accentBg, L"\u5173\u4e8e\u00b7\u8bd5\u7528");
            drawPill(preview->femaleRect, !preview->malePreset ? accentBg : darkBg, !preview->malePreset ? darkFg : lightFg, L"\u5973\u751f");
            drawPill(preview->maleRect, preview->malePreset ? accentBg : darkBg, preview->malePreset ? darkFg : lightFg, L"\u7537\u751f");

            preview->compareRect = {client.right - 118, client.bottom - (preview->panelVisible ? 106 : 40), client.right - 12, client.bottom - (preview->panelVisible ? 78 : 12)};
            drawPill(preview->compareRect, accentBg, darkFg, preview->showOriginal ? L"\u6b63\u5728\u67e5\u770b\u539f\u56fe" : L"\u6309\u4f4f\u5bf9\u6bd4\u539f\u56fe");

            if (preview->panelVisible) {
                RECT bar1 = {12, client.bottom - 72, client.right - 12, client.bottom - 42};
                const wchar_t* avatarName = (preview->avatar >= 0 && (size_t)preview->avatar < preview->avatars.size())
                    ? preview->avatars[(size_t)preview->avatar].name.c_str() : L"Off";
                wchar_t barText1[280];
                swprintf_s(barText1, L"G:%s | M:%s | 0-5 Lip:%s %d%% | A:3D %s%s | T:%s | H:Hide",
                           preview->malePreset ? L"Male" : L"Female",
                           preview->useMakeup ? L"\u7eaf\u6b32" : L"Off",
                           lipNames[preview->lipstick], preview->lipStrength[preview->lipstick],
                           avatarName, preview->avatarDownloading ? L"..." : L"",
                           preview->avatarMode == XM_AVATAR_HEAD_OVERLAY ? L"AR" : L"BG");
                drawPill(bar1, darkBg, lightFg, barText1);

                RECT bar2 = {12, client.bottom - 38, client.right - 12, client.bottom - 10};
                wchar_t barText2[280];
                swprintf_s(barText2, L"B:Blush %s | E:Brow %s | Y:Eye %s | L:LowLight %s | V:BG %s | S:Light %s | C:Key %s",
                           kBlushNames[preview->blush], kBrowNames[preview->brow], kEyeNames[preview->eye],
                           kLowLightNames[preview->lowLight], preview->bgBlur ? L"Blur" : L"Off",
                           kStudioNames[preview->studio], kChromaNames[preview->chroma]);
                drawPill(bar2, darkBg, lightFg, barText2);
            }
        }
        EndPaint(window, &paint);
        return 0;
    }
    case WM_DESTROY:
        KillTimer(window, 1);
        DemoAnalytics::Instance().TrackSessionDepth();
        {
            std::lock_guard<std::mutex> lock(preview->mutex);
            preview->closing = true;
        }
        preview->ready.notify_one();
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(window, message, key, data);
    }
}

int main() {
    DemoAnalytics::Instance().TrackAppLaunch();
    Preview preview;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW windowClass = {};
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    windowClass.lpszClassName = L"SnapBeautySampleWindow";
    if (!RegisterClassW(&windowClass)) return 1;
    HWND window = CreateWindowW(windowClass.lpszClassName, L"SnapBeauty Windows Samples", WS_OVERLAPPEDWINDOW,
                               CW_USEDEFAULT, CW_USEDEFAULT, 840, 540, nullptr, nullptr, instance, &preview);
    if (!window) return 1;
    ShowWindow(window, SW_SHOW);
    std::thread capture(RunCamera, std::ref(preview));
    MSG message;
    BOOL status;
    while ((status = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (status == -1) DestroyWindow(window);
    capture.join();
    DemoAnalytics::Instance().Shutdown(1200);
    return status == -1 ? 1 : 0;
}
