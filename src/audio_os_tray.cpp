#define NOMINMAX
#include <initguid.h>
#include <windows.h>
#include <shellapi.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wctype.h>
#include <gdiplus.h>

#include <algorithm>
#include <string>
#include <vector>
#include <cwctype>

#include <headsetcontrol.hpp>

#define WM_TRAY_ICON (WM_USER + 1)
#define IDC_EXIT     1001

// ============================================================================
// Flyout layout constants
// ============================================================================
static constexpr int FLYOUT_WIDTH               = 300;
static constexpr int FLYOUT_HEADER_HEIGHT       = 90;   // master vol section
static constexpr int FLYOUT_AUTOOFF_HEIGHT      = 40;   // headset-only auto-off row
static constexpr int FLYOUT_APPS_HEADER_HEIGHT  = 28;   // "APPS" label + separator
static constexpr int FLYOUT_ROW_HEIGHT          = 34;   // per-session row
static constexpr int FLYOUT_MAX_VISIBLE_SESSIONS = 5;

// Session row x-positions (absolute in 300px-wide flyout)
static constexpr int SESSION_ICON_X        = 14;
static constexpr int SESSION_NAME_X        = 36;
static constexpr int SESSION_SLIDER_LEFT   = 172;
static constexpr int SESSION_SLIDER_RIGHT  = 262;
static constexpr int SESSION_MUTE_X        = 268;
static constexpr int SESSION_MUTE_SIZE     = 16;

// ============================================================================
// Global state
// ============================================================================
bool  g_headsetOnline        = false;
int   g_batteryPercent       = 0;
bool  g_charging             = false;
bool  g_batteryWarningFired  = false;
DWORD g_autoOffMinutes       = 30;

enum class RouteState { Unknown, Headset, Speakers };
RouteState g_currentRoute = RouteState::Unknown;

HINSTANCE       g_hInstance    = NULL;
HWND            g_hWndMain     = NULL;
HWND            g_hWndFlyout   = NULL;
NOTIFYICONDATAW g_nid          = { 0 };
ULONG_PTR       g_gdiplusToken = 0;

enum class IconType { Headphones, Speakers, Muted };
HICON g_hIconCurrent = NULL;

// Master volume flyout controls
bool  g_isDraggingSlider    = false;
bool  g_isHoveringMute      = false;
bool  g_isHoveringSlider    = false;
int   g_isHoveringAutoOffSeg = -1;

RECT g_muteBtnRect  = { 264, 38, 294, 73 };
int  g_sliderLeft   = 20;
int  g_sliderRight  = 256;
int  g_sliderY      = 55;

// Auto-off segments
int  g_autoOffSegLeft   = 90;
int  g_autoOffSegTop    = 106;
int  g_autoOffSegWidth  = 35;
int  g_autoOffSegHeight = 22;

// ============================================================================
// Per-app audio session state
// ============================================================================
struct AppSession {
    std::wstring        name;
    DWORD               pid;
    HICON               hIcon;
    bool                iconOwned;
    ISimpleAudioVolume* pVolume;  // Owned – Release in CleanupAudioSessions
};

std::vector<AppSession> g_audioSessions;
int  g_sessionScrollOffset      = 0;
int  g_draggingSessionIndex     = -1;
int  g_isHoveringSessionRow     = -1;
int  g_isHoveringSessionMuteIdx = -1;

// ============================================================================
// Helpers
// ============================================================================

// Returns y where session area (header + rows) begins
static int GetSessionAreaTop() {
    return FLYOUT_HEADER_HEIGHT + (g_headsetOnline ? FLYOUT_AUTOOFF_HEIGHT : 0);
}

// Returns total flyout pixel height
static int CalcFlyoutHeight() {
    int h = GetSessionAreaTop();
    if (!g_audioSessions.empty()) {
        h += FLYOUT_APPS_HEADER_HEIGHT;
        h += std::min((int)g_audioSessions.size(), FLYOUT_MAX_VISIBLE_SESSIONS) * FLYOUT_ROW_HEIGHT;
    }
    // Minimum height even with no sessions
    return std::max(h, FLYOUT_HEADER_HEIGHT + (g_headsetOnline ? FLYOUT_AUTOOFF_HEIGHT : 0));
}

// Returns the absolute y for the top of a visible session row (by visible index, 0-based)
static int GetSessionRowTop(int visibleIndex) {
    return GetSessionAreaTop() + FLYOUT_APPS_HEADER_HEIGHT + visibleIndex * FLYOUT_ROW_HEIGHT;
}

// Returns data index at an (x,y) point, or -1 if outside session list area
static int GetSessionIndexAtPoint(int x, int y) {
    (void)x;
    int listTop    = GetSessionAreaTop() + FLYOUT_APPS_HEADER_HEIGHT;
    int numVisible = std::min((int)g_audioSessions.size() - g_sessionScrollOffset, FLYOUT_MAX_VISIBLE_SESSIONS);
    int listBottom = listTop + numVisible * FLYOUT_ROW_HEIGHT;
    if (y < listTop || y >= listBottom) return -1;
    int visIdx = (y - listTop) / FLYOUT_ROW_HEIGHT;
    return g_sessionScrollOffset + visIdx;
}

// Returns visible index (0-based) for a data index, or -1 if not visible
static int GetVisibleIndex(int dataIndex) {
    int vi = dataIndex - g_sessionScrollOffset;
    if (vi < 0 || vi >= FLYOUT_MAX_VISIBLE_SESSIONS) return -1;
    return vi;
}

bool ContainsSubstring(const std::wstring& str, const std::wstring& substr) {
    if (substr.empty()) return true;
    auto it = std::search(str.begin(), str.end(), substr.begin(), substr.end(),
        [](wchar_t ch1, wchar_t ch2){ return towlower(ch1) == towlower(ch2); });
    return it != str.end();
}

// ============================================================================
// Undocumented IPolicyConfig for setting default endpoint
// ============================================================================
DEFINE_GUID(IID_IPolicyConfig,      0xf8679f50, 0x850a, 0x41cf, 0x9c,0x72,0x43,0x0f,0x29,0x02,0x90,0xc8);
DEFINE_GUID(CLSID_PolicyConfigClient,0x870af99c,0x171d,0x4f9e,0xaf,0x0d,0xe6,0x3d,0xf4,0x0c,0x2b,0xc9);

MIDL_INTERFACE("f8679f50-850a-41cf-9c72-430f290290c8")
IPolicyConfig : public IUnknown {
public:
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, BOOL, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX*, WAVEFORMATEX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, BOOL, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, DWORD*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, DWORD) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, BOOL, const PROPERTYKEY*, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, BOOL, const PROPERTYKEY*, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, BOOL) = 0;
};

// ============================================================================
// Registry helpers
// ============================================================================
void SaveAutoOffSetting(DWORD minutes) {
    HKEY hKey;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\AudioOS", 0, NULL,
                        REG_OPTION_NON_VOLATILE, KEY_WRITE, NULL, &hKey, NULL) == ERROR_SUCCESS) {
        RegSetValueExW(hKey, L"AutoOffMinutes", 0, REG_DWORD, (const BYTE*)&minutes, sizeof(minutes));
        RegCloseKey(hKey);
    }
}

DWORD LoadAutoOffSetting() {
    HKEY  hKey;
    DWORD minutes = 30;
    DWORD size    = sizeof(minutes);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\AudioOS", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        RegQueryValueExW(hKey, L"AutoOffMinutes", NULL, NULL, (BYTE*)&minutes, &size);
        RegCloseKey(hKey);
    }
    return minutes;
}

// ============================================================================
// Core Audio – default endpoint routing
// ============================================================================
HRESULT SetDefaultAudioDeviceByName(const std::wstring& name_substring) {
    IMMDeviceEnumerator* pEnumerator = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), (void**)&pEnumerator);
    if (FAILED(hr)) return hr;

    IMMDeviceCollection* pCollection = nullptr;
    hr = pEnumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &pCollection);
    if (FAILED(hr)) { pEnumerator->Release(); return hr; }

    UINT count = 0;
    pCollection->GetCount(&count);

    std::wstring found_device_id;
    bool found = false;

    for (UINT i = 0; i < count && !found; i++) {
        IMMDevice* pDevice = nullptr;
        if (SUCCEEDED(pCollection->Item(i, &pDevice))) {
            IPropertyStore* pProps = nullptr;
            if (SUCCEEDED(pDevice->OpenPropertyStore(STGM_READ, &pProps))) {
                PROPVARIANT varName;
                PropVariantInit(&varName);
                if (SUCCEEDED(pProps->GetValue(PKEY_Device_FriendlyName, &varName)) && varName.vt == VT_LPWSTR) {
                    if (ContainsSubstring(varName.pwszVal, name_substring)) {
                        LPWSTR pwszID = nullptr;
                        if (SUCCEEDED(pDevice->GetId(&pwszID))) {
                            found_device_id = pwszID;
                            CoTaskMemFree(pwszID);
                            found = true;
                        }
                    }
                }
                PropVariantClear(&varName);
                pProps->Release();
            }
            pDevice->Release();
        }
    }

    pCollection->Release();

    if (found) {
        IPolicyConfig* pPolicyConfig = nullptr;
        hr = CoCreateInstance(CLSID_PolicyConfigClient, NULL, CLSCTX_ALL,
                              IID_IPolicyConfig, (LPVOID*)&pPolicyConfig);
        if (SUCCEEDED(hr)) {
            pPolicyConfig->SetDefaultEndpoint(found_device_id.c_str(), eConsole);
            pPolicyConfig->SetDefaultEndpoint(found_device_id.c_str(), eMultimedia);
            pPolicyConfig->SetDefaultEndpoint(found_device_id.c_str(), eCommunications);
            pPolicyConfig->Release();
        }
    } else {
        hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }

    pEnumerator->Release();
    return hr;
}

std::wstring GetCurrentDefaultAudioDeviceName() {
    std::wstring result;
    IMMDeviceEnumerator* pEnumerator = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), (void**)&pEnumerator))) return result;

    IMMDevice* pDefaultDevice = nullptr;
    if (SUCCEEDED(pEnumerator->GetDefaultAudioEndpoint(eRender, eConsole, &pDefaultDevice))) {
        IPropertyStore* pProps = nullptr;
        if (SUCCEEDED(pDefaultDevice->OpenPropertyStore(STGM_READ, &pProps))) {
            PROPVARIANT varName;
            PropVariantInit(&varName);
            if (SUCCEEDED(pProps->GetValue(PKEY_Device_FriendlyName, &varName)) && varName.vt == VT_LPWSTR)
                result = varName.pwszVal;
            PropVariantClear(&varName);
            pProps->Release();
        }
        pDefaultDevice->Release();
    }
    pEnumerator->Release();
    return result;
}

// ============================================================================
// Core Audio – master endpoint volume
// ============================================================================
HRESULT GetDefaultDeviceEndpointVolume(IAudioEndpointVolume** ppEV) {
    if (!ppEV) return E_POINTER;
    *ppEV = nullptr;
    IMMDeviceEnumerator* pEnum = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), (void**)&pEnum);
    if (FAILED(hr)) return hr;
    IMMDevice* pDev = nullptr;
    hr = pEnum->GetDefaultAudioEndpoint(eRender, eConsole, &pDev);
    pEnum->Release();
    if (FAILED(hr)) return hr;
    hr = pDev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, NULL, (void**)ppEV);
    pDev->Release();
    return hr;
}

float GetVolume() {
    IAudioEndpointVolume* pV = nullptr;
    float vol = 0.0f;
    if (SUCCEEDED(GetDefaultDeviceEndpointVolume(&pV))) {
        pV->GetMasterVolumeLevelScalar(&vol);
        pV->Release();
    }
    return vol;
}

void SetVolume(float vol) {
    IAudioEndpointVolume* pV = nullptr;
    if (SUCCEEDED(GetDefaultDeviceEndpointVolume(&pV))) {
        pV->SetMasterVolumeLevelScalar(vol, NULL);
        pV->Release();
    }
}

bool IsMuted() {
    IAudioEndpointVolume* pV = nullptr;
    if (SUCCEEDED(GetDefaultDeviceEndpointVolume(&pV))) {
        BOOL m = FALSE;
        pV->GetMute(&m);
        pV->Release();
        return m != FALSE;
    }
    return false;
}

void SetMuted(bool mute) {
    IAudioEndpointVolume* pV = nullptr;
    if (SUCCEEDED(GetDefaultDeviceEndpointVolume(&pV))) {
        pV->SetMute(mute ? TRUE : FALSE, NULL);
        pV->Release();
    }
}

// ============================================================================
// Per-app session management (WASAPI)
// ============================================================================
void CleanupAudioSessions() {
    for (auto& s : g_audioSessions) {
        if (s.pVolume)              { s.pVolume->Release(); }
        if (s.hIcon && s.iconOwned) { DestroyIcon(s.hIcon); }
    }
    g_audioSessions.clear();
    g_sessionScrollOffset      = 0;
    g_draggingSessionIndex     = -1;
    g_isHoveringSessionRow     = -1;
    g_isHoveringSessionMuteIdx = -1;
}

void EnumerateAudioSessions() {
    CleanupAudioSessions();

    IMMDeviceEnumerator* pEnum = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), (void**)&pEnum))) return;

    IMMDevice* pDev = nullptr;
    HRESULT hr = pEnum->GetDefaultAudioEndpoint(eRender, eConsole, &pDev);
    pEnum->Release();
    if (FAILED(hr)) return;

    IAudioSessionManager2* pMgr = nullptr;
    hr = pDev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, NULL, (void**)&pMgr);
    pDev->Release();
    if (FAILED(hr)) return;

    IAudioSessionEnumerator* pSessEnum = nullptr;
    hr = pMgr->GetSessionEnumerator(&pSessEnum);
    pMgr->Release();
    if (FAILED(hr)) return;

    int count = 0;
    pSessEnum->GetCount(&count);

    for (int i = 0; i < count; ++i) {
        IAudioSessionControl* pCtrl = nullptr;
        if (FAILED(pSessEnum->GetSession(i, &pCtrl))) continue;

        IAudioSessionControl2* pCtrl2 = nullptr;
        pCtrl->QueryInterface(__uuidof(IAudioSessionControl2), (void**)&pCtrl2);
        if (!pCtrl2) { pCtrl->Release(); continue; }

        // Skip expired sessions
        AudioSessionState state = AudioSessionStateExpired;
        pCtrl2->GetState(&state);
        if (state == AudioSessionStateExpired) {
            pCtrl2->Release(); pCtrl->Release(); continue;
        }

        // Obtain per-session volume control (QI on same underlying COM object)
        ISimpleAudioVolume* pVol = nullptr;
        pCtrl->QueryInterface(__uuidof(ISimpleAudioVolume), (void**)&pVol);
        if (!pVol) { pCtrl2->Release(); pCtrl->Release(); continue; }

        DWORD pid = 0;
        pCtrl2->GetProcessId(&pid);

        std::wstring name;
        HICON hIcon     = nullptr;
        bool  iconOwned = false;

        // System sounds special case
        if (S_OK == pCtrl2->IsSystemSoundsSession()) {
            name      = L"System Sounds";
            hIcon     = CopyIcon(LoadIconW(NULL, (LPCWSTR)IDI_ASTERISK));
            iconOwned = true;
        } else {
            // Try the session display name first
            LPWSTR pwszDN = nullptr;
            if (SUCCEEDED(pCtrl2->GetDisplayName(&pwszDN)) && pwszDN && wcslen(pwszDN) > 0)
                name = pwszDN;
            if (pwszDN) CoTaskMemFree(pwszDN);

            // Fall back to deriving name and icon from the owning process
            if (name.empty() && pid > 0) {
                HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
                if (hProc) {
                    wchar_t exePath[MAX_PATH] = {};
                    DWORD   sz = MAX_PATH;
                    if (QueryFullProcessImageNameW(hProc, 0, exePath, &sz)) {
                        // Strip path and extension for a clean display name
                        const wchar_t* fn = wcsrchr(exePath, L'\\');
                        fn = fn ? fn + 1 : exePath;
                        std::wstring exeName(fn);
                        auto dot = exeName.rfind(L'.');
                        if (dot != std::wstring::npos) exeName.resize(dot);
                        if (!exeName.empty()) exeName[0] = towupper(exeName[0]);
                        name = exeName;

                        // Extract 16×16 icon from the EXE on disk
                        SHFILEINFOW sfi = {};
                        if (SHGetFileInfoW(exePath, 0, &sfi, sizeof(sfi),
                                           SHGFI_ICON | SHGFI_SMALLICON)) {
                            hIcon     = sfi.hIcon; // owned by us – DestroyIcon later
                            iconOwned = true;
                        }
                    }
                    CloseHandle(hProc);
                }
            }

            if (name.empty()) name = L"Unknown App";
        }

        // Ultimate fallback icon
        if (!hIcon) {
            hIcon     = CopyIcon(LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION));
            iconOwned = true;
        }

        pCtrl2->Release();
        pCtrl->Release();

        g_audioSessions.push_back({ std::move(name), pid, hIcon, iconOwned, pVol });
    }

    pSessEnum->Release();
}

// ============================================================================
// Headset polling
// ============================================================================
struct PollResult { bool online = false; int battery_percent = 0; bool charging = false; };

PollResult PollHeadset() {
    PollResult pr;
    try {
        auto headsets = headsetcontrol::discover();
        for (auto& headset : headsets) {
            if (headset.vendorId() == 0x1038 &&
                headset.name().find("SteelSeries Arctis Nova 7") != std::string_view::npos) {
                if (headset.supports(CAP_BATTERY_STATUS)) {
                    auto battery_res = headset.getBattery();
                    if (battery_res) {
                        pr.online          = true;
                        pr.battery_percent = battery_res->level_percent;
                        pr.charging        = (battery_res->status == BATTERY_CHARGING);
                        return pr;
                    }
                }
            }
        }
    } catch (...) {}
    return pr;
}

void ApplyAutoOffToHeadset(DWORD minutes) {
    try {
        auto headsets = headsetcontrol::discover();
        for (auto& headset : headsets) {
            if (headset.vendorId() == 0x1038 &&
                headset.name().find("SteelSeries Arctis Nova 7") != std::string_view::npos) {
                auto res = headset.setInactiveTime((uint8_t)minutes);
                (void)res;
                break;
            }
        }
    } catch (...) {}
}

// ============================================================================
// GDI+ vector tray icon creation
// ============================================================================
HICON CreateDynamicIcon(IconType type) {
    int size = GetSystemMetrics(SM_CXSMICON);
    if (size == 0) size = 16;

    BITMAPINFO bmi = { 0 };
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = size;
    bmi.bmiHeader.biHeight      = size;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void*   pBits     = nullptr;
    HBITMAP hColorBmp = CreateDIBSection(NULL, &bmi, DIB_RGB_COLORS, &pBits, NULL, 0);
    if (!hColorBmp) return NULL;

    HDC     hdc    = CreateCompatibleDC(NULL);
    HBITMAP hOldBm = (HBITMAP)SelectObject(hdc, hColorBmp);
    {
        Gdiplus::Graphics g(hdc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));

        Gdiplus::Color     iconColor(255, 255, 255);
        Gdiplus::Pen       pen(iconColor, size / 8.0f);
        Gdiplus::SolidBrush brush(iconColor);

        if (type == IconType::Headphones) {
            float pad = size * 0.15f;
            g.DrawArc(&pen, Gdiplus::RectF(pad, pad, size - pad*2, size - pad*2), 180.0f, 180.0f);
            float ecW = size * 0.18f, ecH = size * 0.35f, ecY = size * 0.45f;
            g.FillRectangle(&brush, pad - ecW/2, ecY, ecW, ecH);
            g.FillRectangle(&brush, size - pad - ecW/2, ecY, ecW, ecH);
        } else if (type == IconType::Speakers) {
            float bW = size*0.22f, bH = size*0.32f, bX = size*0.15f, bY = (size-bH)/2;
            Gdiplus::PointF pts[4] = {
                {bX+bW, bY}, {bX+bW+size*0.22f, bY-size*0.15f},
                {bX+bW+size*0.22f, bY+bH+size*0.15f}, {bX+bW, bY+bH}
            };
            g.FillRectangle(&brush, bX, bY, bW, bH);
            g.FillPolygon(&brush, pts, 4);
            Gdiplus::Pen wp(iconColor, size/12.0f);
            wp.SetStartCap(Gdiplus::LineCapRound); wp.SetEndCap(Gdiplus::LineCapRound);
            float wcX = bX+bW+size*0.15f;
            g.DrawArc(&wp, Gdiplus::RectF(wcX, size*0.3f, size*0.3f, size*0.4f), -45.0f, 90.0f);
            g.DrawArc(&wp, Gdiplus::RectF(wcX+size*0.1f, size*0.2f, size*0.3f, size*0.6f), -45.0f, 90.0f);
        } else { // Muted
            float bW = size*0.22f, bH = size*0.32f, bX = size*0.15f, bY = (size-bH)/2;
            Gdiplus::PointF pts[4] = {
                {bX+bW, bY}, {bX+bW+size*0.22f, bY-size*0.15f},
                {bX+bW+size*0.22f, bY+bH+size*0.15f}, {bX+bW, bY+bH}
            };
            g.FillRectangle(&brush, bX, bY, bW, bH);
            g.FillPolygon(&brush, pts, 4);
            float cs = size*0.25f, cX = bX+bW+size*0.32f, cY = size*0.5f;
            Gdiplus::Pen mp(Gdiplus::Color(231, 76, 60), size/8.0f);
            mp.SetStartCap(Gdiplus::LineCapRound); mp.SetEndCap(Gdiplus::LineCapRound);
            g.DrawLine(&mp, cX-cs/2, cY-cs/2, cX+cs/2, cY+cs/2);
            g.DrawLine(&mp, cX-cs/2, cY+cs/2, cX+cs/2, cY-cs/2);
        }
    }
    SelectObject(hdc, hOldBm);
    DeleteDC(hdc);

    HBITMAP  hMaskBmp = CreateBitmap(size, size, 1, 1, NULL);
    ICONINFO ii       = { TRUE, 0, 0, hMaskBmp, hColorBmp };
    HICON    hIcon    = CreateIconIndirect(&ii);
    DeleteObject(hMaskBmp);
    DeleteObject(hColorBmp);
    return hIcon;
}

// ============================================================================
// Tray icon management
// ============================================================================
void InitializeTrayIcon(HWND hWnd) {
    g_nid.cbSize          = sizeof(g_nid);
    g_nid.hWnd            = hWnd;
    g_nid.uID             = 1;
    g_nid.uFlags          = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY_ICON;
    g_hIconCurrent        = CreateDynamicIcon(IconType::Speakers);
    g_nid.hIcon           = g_hIconCurrent;
    wcsncpy_s(g_nid.szTip, L"AudioOS: Scanning...", _TRUNCATE);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
}

void UpdateTrayIcon(HWND hWnd, bool online, int battery_percent, bool charging) {
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd   = hWnd;
    g_nid.uID    = 1;
    g_nid.uFlags = NIF_TIP | NIF_ICON;

    float vol   = GetVolume();
    bool  muted = IsMuted();

    std::wstring tip;
    IconType desiredIcon = IconType::Speakers;

    if (online) {
        desiredIcon = IconType::Headphones;
        tip         = L"Headset: " + std::to_wstring(battery_percent) + L"%";
        if (charging) tip += L" (Charging)";
    } else {
        tip = L"Headset: Off (Speakers Active)";
    }

    if (muted) {
        desiredIcon = IconType::Muted;
        tip += L" [MUTED]";
    } else {
        tip += L"\nVolume: " + std::to_wstring((int)(vol * 100.0f + 0.5f)) + L"%";
    }

    wcsncpy_s(g_nid.szTip, tip.c_str(), _TRUNCATE);

    HICON hNew = CreateDynamicIcon(desiredIcon);
    if (hNew) {
        g_nid.hIcon = hNew;
        Shell_NotifyIconW(NIM_MODIFY, &g_nid);
        if (g_hIconCurrent) DestroyIcon(g_hIconCurrent);
        g_hIconCurrent = hNew;
    } else {
        Shell_NotifyIconW(NIM_MODIFY, &g_nid);
    }
}

void CleanupTrayIcon() {
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    if (g_hIconCurrent) { DestroyIcon(g_hIconCurrent); g_hIconCurrent = NULL; }
}

// ============================================================================
// Headset poll + audio routing
// ============================================================================
void PerformPollAndRoute(HWND hWnd) {
    PollResult pr = PollHeadset();

    bool headsetBecameOnline = (!g_headsetOnline && pr.online);
    g_headsetOnline   = pr.online;
    g_batteryPercent  = pr.battery_percent;
    g_charging        = pr.charging;

    if (headsetBecameOnline) ApplyAutoOffToHeadset(g_autoOffMinutes);

    // Low battery single-fire balloon (≤ 20%, not charging)
    if (g_headsetOnline && !g_charging) {
        if (g_batteryPercent <= 20 && !g_batteryWarningFired) {
            NOTIFYICONDATAW nidInfo = { sizeof(nidInfo) };
            nidInfo.hWnd      = hWnd;
            nidInfo.uID       = 1;
            nidInfo.uFlags    = NIF_INFO;
            nidInfo.dwInfoFlags = NIIF_WARNING;
            wcsncpy_s(nidInfo.szInfoTitle, L"AudioOS: Low Battery", _TRUNCATE);
            wcsncpy_s(nidInfo.szInfo,
                (L"Headset battery at " + std::to_wstring(g_batteryPercent) + L"%. Please charge.").c_str(),
                _TRUNCATE);
            Shell_NotifyIconW(NIM_MODIFY, &nidInfo);
            g_batteryWarningFired = true;
        } else if (g_batteryPercent > 20) {
            g_batteryWarningFired = false;
        }
    } else {
        g_batteryWarningFired = false;
    }

    UpdateTrayIcon(hWnd, g_headsetOnline, g_batteryPercent, g_charging);

    RouteState   desiredRoute = g_headsetOnline ? RouteState::Headset : RouteState::Speakers;
    std::wstring targetName   = g_headsetOnline ? L"Headphones" : L"PreSonus Eris Sub 8BT";

    bool needUpdate = (g_currentRoute != desiredRoute);
    if (!needUpdate) {
        if (!ContainsSubstring(GetCurrentDefaultAudioDeviceName(), targetName))
            needUpdate = true;
    }

    if (needUpdate) {
        HRESULT hr = SetDefaultAudioDeviceByName(targetName);
        g_currentRoute = SUCCEEDED(hr) ? desiredRoute : RouteState::Unknown;
    }
}

// ============================================================================
// GDI+ helper: draw a small speaker / mute icon centred at (cx, cy)
// ============================================================================
static void DrawSmallSpeaker(Gdiplus::Graphics& g, float cx, float cy, bool muted) {
    Gdiplus::Color baseCol = muted ? Gdiplus::Color(231, 76, 60) : Gdiplus::Color(160, 160, 160);
    Gdiplus::SolidBrush br(baseCol);
    Gdiplus::Pen  pen(baseCol, 1.2f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);

    // Body rectangle
    g.FillRectangle(&br, cx - 6.5f, cy - 3.0f, 3.5f, 6.0f);
    // Horn triangle
    Gdiplus::PointF pts[4] = {
        { cx - 3.0f, cy - 3.0f }, { cx + 1.5f, cy - 6.5f },
        { cx + 1.5f, cy + 6.5f }, { cx - 3.0f, cy + 3.0f }
    };
    g.FillPolygon(&br, pts, 4);

    if (muted) {
        Gdiplus::Pen xp(Gdiplus::Color(231, 76, 60), 1.8f);
        xp.SetStartCap(Gdiplus::LineCapRound); xp.SetEndCap(Gdiplus::LineCapRound);
        g.DrawLine(&xp, cx + 2.0f, cy - 5.0f, cx + 8.0f, cy + 5.0f);
        g.DrawLine(&xp, cx + 2.0f, cy + 5.0f, cx + 8.0f, cy - 5.0f);
    } else {
        g.DrawArc(&pen, Gdiplus::RectF(cx, cy - 5.0f, 7.0f, 10.0f), -50.0f, 100.0f);
    }
}

// ============================================================================
// Flyout position helper
// ============================================================================
POINT GetFlyoutPosition(int width, int height) {
    NOTIFYICONIDENTIFIER nidId = { sizeof(nidId) };
    nidId.hWnd = g_hWndMain;
    nidId.uID  = 1;
    RECT rcIcon = {}, rcWork = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &rcWork, 0);
    POINT pt = {};

    if (SUCCEEDED(Shell_NotifyIconGetRect(&nidId, &rcIcon))) {
        pt.x = rcIcon.left + (rcIcon.right - rcIcon.left) / 2 - width / 2;
        pt.x = std::max(pt.x, rcWork.left);
        pt.x = std::min(pt.x, rcWork.right - width);
        pt.y = (rcIcon.top > rcWork.bottom - 100) ? rcIcon.top - height - 10
                                                   : rcIcon.bottom + 10;
    } else {
        GetCursorPos(&pt);
        pt.x -= width / 2;
        pt.y -= height + 10;
        pt.x = std::max(pt.x, rcWork.left);
        pt.x = std::min(pt.x, rcWork.right - width);
        pt.y = std::max(pt.y, rcWork.top);
        pt.y = std::min(pt.y, rcWork.bottom - height);
    }
    return pt;
}

// ============================================================================
// Flyout window procedure
// ============================================================================
LRESULT CALLBACK FlyoutWndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hWnd, &ps);

        RECT rc; GetClientRect(hWnd, &rc);
        int w = rc.right, h = rc.bottom;

        // Double-buffer
        HDC     hdcMem = CreateCompatibleDC(hdc);
        HBITMAP hBmp   = CreateCompatibleBitmap(hdc, w, h);
        HBITMAP hOld   = (HBITMAP)SelectObject(hdcMem, hBmp);

        // ── GDI+ rendering ────────────────────────────────────────────────
        {
            Gdiplus::Graphics g(hdcMem);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.Clear(Gdiplus::Color(28, 28, 28));

            Gdiplus::FontFamily ff(L"Segoe UI");
            Gdiplus::Font fontBold(&ff, 11.0f, Gdiplus::FontStyleBold,    Gdiplus::UnitPoint);
            Gdiplus::Font fontSub (&ff,  9.5f, Gdiplus::FontStyleRegular, Gdiplus::UnitPoint);
            Gdiplus::Font fontMini(&ff,  8.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPoint);

            Gdiplus::SolidBrush white(Gdiplus::Color(255,255,255));
            Gdiplus::SolidBrush gray (Gdiplus::Color(160,160,160));
            Gdiplus::SolidBrush dim  (Gdiplus::Color(100,100,100));

            // ── Device name + battery ──────────────────────────────────────
            std::wstring deviceLabel = g_headsetOnline ? L"Headphones" : L"Speakers";
            g.DrawString(deviceLabel.c_str(), -1, &fontBold, Gdiplus::PointF(16.0f, 14.0f), &white);

            if (g_headsetOnline) {
                std::wstring batStr = L"Battery: " + std::to_wstring(g_batteryPercent) + L"%";
                if (g_charging) batStr += L" (Charging)";
                g.DrawString(batStr.c_str(), -1, &fontSub, Gdiplus::PointF(16.0f, 34.0f), &gray);
            } else {
                g.DrawString(L"Active Speakers", -1, &fontSub, Gdiplus::PointF(16.0f, 34.0f), &gray);
            }

            // ── Master volume slider ───────────────────────────────────────
            float vol   = GetVolume();
            bool  muted = IsMuted();
            int   curX  = g_sliderLeft + (int)(vol * (g_sliderRight - g_sliderLeft));

            {   Gdiplus::Pen tp(Gdiplus::Color(80,80,80), 6.0f);
                tp.SetStartCap(Gdiplus::LineCapRound); tp.SetEndCap(Gdiplus::LineCapRound);
                g.DrawLine(&tp, (float)g_sliderLeft, (float)g_sliderY, (float)g_sliderRight, (float)g_sliderY); }

            Gdiplus::Color acol = muted ? Gdiplus::Color(100,100,100) : Gdiplus::Color(0,120,215);
            {   Gdiplus::Pen ap(acol, 6.0f);
                ap.SetStartCap(Gdiplus::LineCapRound); ap.SetEndCap(Gdiplus::LineCapRound);
                if (curX > g_sliderLeft)
                    g.DrawLine(&ap, (float)g_sliderLeft, (float)g_sliderY, (float)curX, (float)g_sliderY); }

            float thumbR = g_isHoveringSlider ? 9.0f : 7.0f;
            g.FillEllipse(&white, (float)curX-thumbR, (float)g_sliderY-thumbR, thumbR*2, thumbR*2);

            // ── Mute button ────────────────────────────────────────────────
            float bx = (float)g_muteBtnRect.left, by = (float)g_muteBtnRect.top;
            float bw = (float)(g_muteBtnRect.right - g_muteBtnRect.left);
            float bh = (float)(g_muteBtnRect.bottom - g_muteBtnRect.top);
            Gdiplus::Color btnBg = muted ? Gdiplus::Color(231,76,60)
                                         : (g_isHoveringMute ? Gdiplus::Color(70,70,70)
                                                              : Gdiplus::Color(50,50,50));
            { Gdiplus::SolidBrush bb(btnBg); g.FillRectangle(&bb, bx, by, bw, bh); }
            { Gdiplus::Pen bp(Gdiplus::Color(90,90,90), 1.0f); g.DrawRectangle(&bp, bx, by, bw, bh); }
            DrawSmallSpeaker(g, bx + bw/2.0f, by + bh/2.0f, muted);

            // ── Auto-off segmented control (headset only) ──────────────────
            if (g_headsetOnline) {
                g.DrawString(L"Auto-Off:", -1, &fontSub,
                             Gdiplus::PointF(16.0f, (float)(g_autoOffSegTop + 2)), &gray);

                static const DWORD   segVals[5] = { 0, 5, 10, 30, 60 };
                static const wchar_t* segLbls[5] = { L"Off", L"5m", L"10m", L"30m", L"60m" };

                for (int i = 0; i < 5; ++i) {
                    float sx = (float)(g_autoOffSegLeft + i * g_autoOffSegWidth);
                    float sy = (float)g_autoOffSegTop;
                    float sw = (float)g_autoOffSegWidth - 1.0f;
                    float sh = (float)g_autoOffSegHeight;
                    bool sel = (g_autoOffMinutes == segVals[i]);
                    bool hov = (g_isHoveringAutoOffSeg == i);
                    Gdiplus::Color sgBg = sel ? Gdiplus::Color(0,120,215)
                                              : (hov ? Gdiplus::Color(70,70,70) : Gdiplus::Color(48,48,48));
                    { Gdiplus::SolidBrush sb(sgBg); g.FillRectangle(&sb, sx, sy, sw, sh); }
                    { Gdiplus::Pen sp(Gdiplus::Color(80,80,80), 1.0f); g.DrawRectangle(&sp, sx, sy, sw, sh); }
                    Gdiplus::SolidBrush lt(sel ? Gdiplus::Color(255,255,255) : Gdiplus::Color(170,170,170));
                    Gdiplus::StringFormat sf;
                    sf.SetAlignment(Gdiplus::StringAlignmentCenter);
                    g.DrawString(segLbls[i], -1, &fontMini, Gdiplus::RectF(sx, sy+4.0f, sw, sh), &sf, &lt);
                }
            }

            // ── Apps header + separator ────────────────────────────────────
            if (!g_audioSessions.empty()) {
                int satTop = GetSessionAreaTop();
                { Gdiplus::Pen sep(Gdiplus::Color(50,50,50), 1.0f);
                  g.DrawLine(&sep, 0.0f, (float)satTop, (float)FLYOUT_WIDTH, (float)satTop); }
                g.DrawString(L"APPS", -1, &fontMini,
                             Gdiplus::PointF(16.0f, (float)(satTop + 7)), &dim);

                // Session scroll indicator
                int total   = (int)g_audioSessions.size();
                int visible = std::min(total - g_sessionScrollOffset, FLYOUT_MAX_VISIBLE_SESSIONS);

                if (total > FLYOUT_MAX_VISIBLE_SESSIONS) {
                    std::wstring scrollHint = std::to_wstring(g_sessionScrollOffset + 1) + L"–" +
                        std::to_wstring(g_sessionScrollOffset + visible) + L" / " +
                        std::to_wstring(total);
                    Gdiplus::StringFormat rAlign;
                    rAlign.SetAlignment(Gdiplus::StringAlignmentFar);
                    g.DrawString(scrollHint.c_str(), -1, &fontMini,
                                 Gdiplus::RectF(0.0f, (float)(satTop + 7), (float)(FLYOUT_WIDTH - 12), 16.0f),
                                 &rAlign, &dim);
                }

                // ── Session rows ───────────────────────────────────────────
                for (int vi = 0; vi < visible; ++vi) {
                    int di   = g_sessionScrollOffset + vi;
                    auto& s  = g_audioSessions[di];
                    int   ry = GetSessionRowTop(vi);

                    // Read live volume/mute from the COM session
                    float sVol = 0.0f;
                    BOOL  sMute = FALSE;
                    if (s.pVolume) {
                        s.pVolume->GetMasterVolume(&sVol);
                        s.pVolume->GetMute(&sMute);
                    }
                    bool sMuted = sMute != FALSE;

                    // Hover row highlight
                    if (g_isHoveringSessionRow == di) {
                        Gdiplus::SolidBrush rowHl(Gdiplus::Color(40,40,40));
                        g.FillRectangle(&rowHl, 0.0f, (float)ry, (float)FLYOUT_WIDTH, (float)FLYOUT_ROW_HEIGHT);
                    }

                    // App name (with ellipsis clipping)
                    Gdiplus::StringFormat trim;
                    trim.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
                    trim.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
                    Gdiplus::SolidBrush nameBr(Gdiplus::Color(220,220,220));
                    g.DrawString(s.name.c_str(), -1, &fontSub,
                                 Gdiplus::RectF((float)SESSION_NAME_X, (float)(ry + 10),
                                               (float)(SESSION_SLIDER_LEFT - SESSION_NAME_X - 8), 16.0f),
                                 &trim, &nameBr);

                    // Slider track
                    int slY = ry + FLYOUT_ROW_HEIGHT / 2;
                    { Gdiplus::Pen tp(Gdiplus::Color(72,72,72), 4.0f);
                      tp.SetStartCap(Gdiplus::LineCapRound); tp.SetEndCap(Gdiplus::LineCapRound);
                      g.DrawLine(&tp, (float)SESSION_SLIDER_LEFT, (float)slY,
                                     (float)SESSION_SLIDER_RIGHT, (float)slY); }

                    // Slider active fill
                    int sActX = SESSION_SLIDER_LEFT +
                                (int)(sVol * (SESSION_SLIDER_RIGHT - SESSION_SLIDER_LEFT));
                    Gdiplus::Color sActCol = sMuted ? Gdiplus::Color(90,90,90) : Gdiplus::Color(0,120,215);
                    if (sActX > SESSION_SLIDER_LEFT) {
                        Gdiplus::Pen ap(sActCol, 4.0f);
                        ap.SetStartCap(Gdiplus::LineCapRound); ap.SetEndCap(Gdiplus::LineCapRound);
                        g.DrawLine(&ap, (float)SESSION_SLIDER_LEFT, (float)slY, (float)sActX, (float)slY);
                    }

                    // Slider thumb
                    float tR = (g_draggingSessionIndex == di) ? 7.0f : 5.5f;
                    g.FillEllipse(&white, (float)sActX-tR, (float)slY-tR, tR*2, tR*2);

                    // Mute speaker icon
                    DrawSmallSpeaker(g,
                                     (float)(SESSION_MUTE_X + SESSION_MUTE_SIZE/2),
                                     (float)(ry + FLYOUT_ROW_HEIGHT/2),
                                     sMuted);
                }
            }
        } // end GDI+ scope

        // ── Draw app icons via GDI (after GDI+ to avoid interop flush issues) ──
        if (!g_audioSessions.empty()) {
            int satTop  = GetSessionAreaTop();
            int visible = std::min((int)g_audioSessions.size() - g_sessionScrollOffset,
                                   FLYOUT_MAX_VISIBLE_SESSIONS);
            for (int vi = 0; vi < visible; ++vi) {
                int di   = g_sessionScrollOffset + vi;
                auto& s  = g_audioSessions[di];
                int   ry = GetSessionRowTop(vi);
                if (s.hIcon)
                    DrawIconEx(hdcMem, SESSION_ICON_X, ry + (FLYOUT_ROW_HEIGHT - 16) / 2,
                               s.hIcon, 16, 16, 0, NULL, DI_NORMAL);
                (void)satTop; // suppress warning
            }
        }

        BitBlt(hdc, 0, 0, w, h, hdcMem, 0, 0, SRCCOPY);
        SelectObject(hdcMem, hOld);
        DeleteObject(hBmp);
        DeleteDC(hdcMem);
        EndPaint(hWnd, &ps);
        break;
    }

    // ── Mouse tracking ──────────────────────────────────────────────────────
    case WM_MOUSEMOVE: {
        int x = (short)LOWORD(lParam);
        int y = (short)HIWORD(lParam);
        POINT pt = { x, y };

        bool lastHM  = g_isHoveringMute;
        bool lastHS  = g_isHoveringSlider;
        int  lastAO  = g_isHoveringAutoOffSeg;
        int  lastSR  = g_isHoveringSessionRow;
        int  lastSMi = g_isHoveringSessionMuteIdx;

        g_isHoveringMute   = PtInRect(&g_muteBtnRect, pt) != FALSE;
        g_isHoveringSlider = (x >= g_sliderLeft-5 && x <= g_sliderRight+5 &&
                              y >= g_sliderY-10   && y <= g_sliderY+10);

        if (g_headsetOnline && y >= g_autoOffSegTop && y <= g_autoOffSegTop + g_autoOffSegHeight &&
            x >= g_autoOffSegLeft && x <= g_autoOffSegLeft + 5 * g_autoOffSegWidth)
            g_isHoveringAutoOffSeg = (x - g_autoOffSegLeft) / g_autoOffSegWidth;
        else
            g_isHoveringAutoOffSeg = -1;

        // Session row / slider dragging
        int hoverSess = GetSessionIndexAtPoint(x, y);
        g_isHoveringSessionRow = hoverSess;

        int muteHover = -1;
        if (hoverSess >= 0) {
            int vi = GetVisibleIndex(hoverSess);
            if (vi >= 0) {
                int ry = GetSessionRowTop(vi);
                if (x >= SESSION_MUTE_X && x <= SESSION_MUTE_X + SESSION_MUTE_SIZE &&
                    y >= ry + 8         && y <= ry + FLYOUT_ROW_HEIGHT - 8)
                    muteHover = hoverSess;
            }
        }
        g_isHoveringSessionMuteIdx = muteHover;

        if (g_isDraggingSlider) {
            float v = std::max(0.0f, std::min(1.0f,
                (float)(x - g_sliderLeft) / (g_sliderRight - g_sliderLeft)));
            SetVolume(v);
            UpdateTrayIcon(g_hWndMain, g_headsetOnline, g_batteryPercent, g_charging);
            InvalidateRect(hWnd, NULL, FALSE);
        } else if (g_draggingSessionIndex >= 0) {
            auto& s = g_audioSessions[g_draggingSessionIndex];
            if (s.pVolume) {
                float v = std::max(0.0f, std::min(1.0f,
                    (float)(x - SESSION_SLIDER_LEFT) / (SESSION_SLIDER_RIGHT - SESSION_SLIDER_LEFT)));
                s.pVolume->SetMasterVolume(v, NULL);
            }
            InvalidateRect(hWnd, NULL, FALSE);
        } else if (lastHM != g_isHoveringMute || lastHS != g_isHoveringSlider ||
                   lastAO != g_isHoveringAutoOffSeg || lastSR != g_isHoveringSessionRow ||
                   lastSMi != g_isHoveringSessionMuteIdx) {
            InvalidateRect(hWnd, NULL, FALSE);
        }

        TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hWnd };
        TrackMouseEvent(&tme);
        break;
    }

    case WM_MOUSELEAVE: {
        g_isHoveringMute           = false;
        g_isHoveringSlider         = false;
        g_isHoveringAutoOffSeg     = -1;
        g_isHoveringSessionRow     = -1;
        g_isHoveringSessionMuteIdx = -1;
        InvalidateRect(hWnd, NULL, FALSE);
        break;
    }

    // ── Mouse buttons ───────────────────────────────────────────────────────
    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(lParam);
        int y = (short)HIWORD(lParam);
        POINT pt = { x, y };

        if (PtInRect(&g_muteBtnRect, pt)) {
            SetMuted(!IsMuted());
            UpdateTrayIcon(g_hWndMain, g_headsetOnline, g_batteryPercent, g_charging);
            InvalidateRect(hWnd, NULL, FALSE);

        } else if (x >= g_sliderLeft-5 && x <= g_sliderRight+5 &&
                   y >= g_sliderY-10   && y <= g_sliderY+10) {
            g_isDraggingSlider = true;
            SetCapture(hWnd);
            float v = std::max(0.0f, std::min(1.0f,
                (float)(x - g_sliderLeft) / (g_sliderRight - g_sliderLeft)));
            SetVolume(v);
            UpdateTrayIcon(g_hWndMain, g_headsetOnline, g_batteryPercent, g_charging);
            InvalidateRect(hWnd, NULL, FALSE);

        } else if (g_headsetOnline &&
                   x >= g_autoOffSegLeft && x <= g_autoOffSegLeft + 5*g_autoOffSegWidth &&
                   y >= g_autoOffSegTop  && y <= g_autoOffSegTop + g_autoOffSegHeight) {
            int idx = (x - g_autoOffSegLeft) / g_autoOffSegWidth;
            if (idx >= 0 && idx < 5) {
                static const DWORD segVals[5] = { 0, 5, 10, 30, 60 };
                g_autoOffMinutes = segVals[idx];
                SaveAutoOffSetting(g_autoOffMinutes);
                ApplyAutoOffToHeadset(g_autoOffMinutes);
                InvalidateRect(hWnd, NULL, FALSE);
            }

        } else {
            // Check session mute button first
            int sessIdx = GetSessionIndexAtPoint(x, y);
            if (sessIdx >= 0 && sessIdx < (int)g_audioSessions.size()) {
                int vi = GetVisibleIndex(sessIdx);
                auto& s = g_audioSessions[sessIdx];
                if (vi >= 0) {
                    int ry = GetSessionRowTop(vi);

                    // Mute toggle?
                    if (x >= SESSION_MUTE_X && x <= SESSION_MUTE_X + SESSION_MUTE_SIZE &&
                        y >= ry + 6         && y <= ry + FLYOUT_ROW_HEIGHT - 6) {
                        if (s.pVolume) {
                            BOOL m = FALSE;
                            s.pVolume->GetMute(&m);
                            s.pVolume->SetMute(!m, NULL);
                        }
                        InvalidateRect(hWnd, NULL, FALSE);

                    // Slider drag?
                    } else if (x >= SESSION_SLIDER_LEFT - 5 && x <= SESSION_SLIDER_RIGHT + 5 &&
                               y >= ry + 6                   && y <= ry + FLYOUT_ROW_HEIGHT - 6) {
                        g_draggingSessionIndex = sessIdx;
                        SetCapture(hWnd);
                        if (s.pVolume) {
                            float v = std::max(0.0f, std::min(1.0f,
                                (float)(x - SESSION_SLIDER_LEFT) /
                                (SESSION_SLIDER_RIGHT - SESSION_SLIDER_LEFT)));
                            s.pVolume->SetMasterVolume(v, NULL);
                        }
                        InvalidateRect(hWnd, NULL, FALSE);
                    }
                }
            }
        }
        break;
    }

    case WM_LBUTTONUP: {
        if (g_isDraggingSlider) {
            g_isDraggingSlider = false;
            ReleaseCapture();
            InvalidateRect(hWnd, NULL, FALSE);
        }
        if (g_draggingSessionIndex >= 0) {
            g_draggingSessionIndex = -1;
            ReleaseCapture();
            InvalidateRect(hWnd, NULL, FALSE);
        }
        break;
    }

    case WM_MOUSEWHEEL: {
        short zDelta = GET_WHEEL_DELTA_WPARAM(wParam);
        POINT curPos; GetCursorPos(&curPos); ScreenToClient(hWnd, &curPos);

        int sessListTop = GetSessionAreaTop() + FLYOUT_APPS_HEADER_HEIGHT;
        if (!g_audioSessions.empty() && curPos.y >= sessListTop) {
            // Scroll the session list
            if (zDelta < 0 && g_sessionScrollOffset + FLYOUT_MAX_VISIBLE_SESSIONS < (int)g_audioSessions.size())
                g_sessionScrollOffset++;
            else if (zDelta > 0 && g_sessionScrollOffset > 0)
                g_sessionScrollOffset--;
        } else {
            // Master volume adjust
            float v = GetVolume() + (zDelta > 0 ? 0.02f : -0.02f);
            v = std::max(0.0f, std::min(1.0f, v));
            SetVolume(v);
            UpdateTrayIcon(g_hWndMain, g_headsetOnline, g_batteryPercent, g_charging);
        }
        InvalidateRect(hWnd, NULL, FALSE);
        break;
    }

    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE)
            DestroyWindow(hWnd);
        break;

    case WM_DESTROY:
        CleanupAudioSessions();
        g_hWndFlyout = NULL;
        break;

    default:
        return DefWindowProcW(hWnd, message, wParam, lParam);
    }
    return 0;
}

// ============================================================================
// Create flyout window
// ============================================================================
void CreateFlyout(HWND hWndParent) {
    if (g_hWndFlyout) return;

    EnumerateAudioSessions();

    int flyH = CalcFlyoutHeight();
    POINT pt = GetFlyoutPosition(FLYOUT_WIDTH, flyH);

    const wchar_t kFlyoutClass[] = L"AudioOSFlyoutClass";

    WNDCLASSEXW wcf = { sizeof(wcf) };
    wcf.lpfnWndProc   = FlyoutWndProc;
    wcf.hInstance     = g_hInstance;
    wcf.lpszClassName = kFlyoutClass;
    wcf.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wcf.hbrBackground = CreateSolidBrush(RGB(28, 28, 28));
    RegisterClassExW(&wcf);

    g_hWndFlyout = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kFlyoutClass, L"AudioOS",
        WS_POPUP, pt.x, pt.y, FLYOUT_WIDTH, flyH,
        hWndParent, NULL, g_hInstance, NULL);

    if (g_hWndFlyout) {
        HRGN hRgn = CreateRoundRectRgn(0, 0, FLYOUT_WIDTH, flyH, 12, 12);
        SetWindowRgn(g_hWndFlyout, hRgn, TRUE);
        ShowWindow(g_hWndFlyout, SW_SHOW);
        SetForegroundWindow(g_hWndFlyout);
    }
}

// ============================================================================
// Main hidden window procedure
// ============================================================================
LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE:
        g_hWndMain = hWnd;
        InitializeTrayIcon(hWnd);
        PerformPollAndRoute(hWnd);
        SetTimer(hWnd, 1, 5000, NULL);   // headset poll
        SetTimer(hWnd, 2, 1000,  NULL);  // master volume/mute poll
        break;

    case WM_TIMER:
        if (wParam == 1) {
            PerformPollAndRoute(hWnd);
        } else if (wParam == 2) {
            UpdateTrayIcon(hWnd, g_headsetOnline, g_batteryPercent, g_charging);
            if (g_hWndFlyout) InvalidateRect(g_hWndFlyout, NULL, FALSE);
        }
        break;

    case WM_TRAY_ICON:
        if (lParam == WM_RBUTTONUP) {
            HMENU hMenu = CreatePopupMenu();
            if (hMenu) {
                std::wstring status;
                if (g_headsetOnline) {
                    status = L"Headset: " + std::to_wstring(g_batteryPercent) + L"%";
                    if (g_charging) status += L" (Charging)";
                } else {
                    status = L"Headset: Off (Speakers Active)";
                }
                AppendMenuW(hMenu, MF_STRING | MF_GRAYED | MF_DISABLED, 0, status.c_str());
                AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
                AppendMenuW(hMenu, MF_STRING, IDC_EXIT, L"Exit");

                POINT pt; GetCursorPos(&pt);
                SetForegroundWindow(hWnd);
                TrackPopupMenu(hMenu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hWnd, NULL);
                PostMessage(hWnd, WM_NULL, 0, 0);
                DestroyMenu(hMenu);
            }
        } else if (lParam == WM_LBUTTONUP) {
            if (g_hWndFlyout) DestroyWindow(g_hWndFlyout);
            else              CreateFlyout(hWnd);
        }
        break;

    case WM_COMMAND:
        if (LOWORD(wParam) == IDC_EXIT) DestroyWindow(hWnd);
        break;

    case WM_DESTROY:
        KillTimer(hWnd, 1);
        KillTimer(hWnd, 2);
        if (g_hWndFlyout) DestroyWindow(g_hWndFlyout);
        CleanupTrayIcon();
        PostQuitMessage(0);
        break;

    default:
        return DefWindowProcW(hWnd, message, wParam, lParam);
    }
    return 0;
}

// ============================================================================
// Entry point
// ============================================================================
int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int) {
    g_hInstance = hInstance;

    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED))) return 1;

    g_autoOffMinutes = LoadAutoOffSetting();

    Gdiplus::GdiplusStartupInput gdiplusInput;
    Gdiplus::GdiplusStartup(&g_gdiplusToken, &gdiplusInput, NULL);

    const wchar_t kClassName[] = L"AudioOSTrayClass";
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInstance;
    wc.lpszClassName = kClassName;

    if (!RegisterClassExW(&wc)) {
        Gdiplus::GdiplusShutdown(g_gdiplusToken);
        CoUninitialize();
        return 1;
    }

    HWND hWnd = CreateWindowExW(0, kClassName, L"AudioOS", 0,
                                0, 0, 0, 0, NULL, NULL, hInstance, NULL);
    if (!hWnd) {
        Gdiplus::GdiplusShutdown(g_gdiplusToken);
        CoUninitialize();
        return 1;
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    Gdiplus::GdiplusShutdown(g_gdiplusToken);
    CoUninitialize();
    return (int)msg.wParam;
}
