#define NOMINMAX
#include <initguid.h>
#include <windows.h>
#include <shellapi.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wctype.h>

#include <algorithm>
#include <string>
#include <vector>
#include <cwctype>

#include <headsetcontrol.hpp>

#define WM_TRAY_ICON (WM_USER + 1)
#define IDC_EXIT 1001

// Global state variables
bool g_headsetOnline = false;
int g_batteryPercent = 0;
bool g_charging = false;

enum class RouteState { Unknown, Headset, Speakers };
RouteState g_currentRoute = RouteState::Unknown;

HINSTANCE g_hInstance = NULL;
NOTIFYICONDATAW g_nid = { 0 };

// Case-insensitive substring match helper
bool ContainsSubstring(const std::wstring& str, const std::wstring& substr) {
    if (substr.empty()) return true;
    auto it = std::search(
        str.begin(), str.end(),
        substr.begin(), substr.end(),
        [](wchar_t ch1, wchar_t ch2) {
            return towlower(ch1) == towlower(ch2);
        }
    );
    return it != str.end();
}

// Undocumented Windows Core Audio API interface for setting default playback devices
// GUID for IPolicyConfig: {f8679f50-850a-41cf-9c72-430f290290c8}
DEFINE_GUID(IID_IPolicyConfig, 0xf8679f50, 0x850a, 0x41cf, 0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8);

// GUID for the PolicyConfigClient COM class: {870af99c-171d-4f9e-af0d-e63df40c2bc9}
DEFINE_GUID(CLSID_PolicyConfigClient, 0x870af99c, 0x171d, 0x4f9e, 0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9);

MIDL_INTERFACE("f8679f50-850a-41cf-9c72-430f290290c8")
IPolicyConfig : public IUnknown
{
public:
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR pszDeviceName, WAVEFORMATEX **ppFormat) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR pszDeviceName, BOOL bDefault, WAVEFORMATEX **ppFormat) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR pszDeviceName) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR pszDeviceName, WAVEFORMATEX *pEndpointFormat, WAVEFORMATEX *MixFormat) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR pszDeviceName, BOOL bDefault, PINT64 pmftDefaultPeriod, PINT64 pmftMinimumPeriod) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR pszDeviceName, PINT64 pmftPeriod) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR pszDeviceName, DWORD *pMode) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR pszDeviceName, DWORD mode) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR pszDeviceName, BOOL bFxStore, const PROPERTYKEY *key, PROPVARIANT *pv) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR pszDeviceName, BOOL bFxStore, const PROPERTYKEY *key, PROPVARIANT *pv) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR pszDeviceName, ERole role) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR pszDeviceName, BOOL bVisible) = 0;
};

// Set default playback endpoint by substring of friendly name
HRESULT SetDefaultAudioDeviceByName(const std::wstring& name_substring) {
    IMMDeviceEnumerator* pEnumerator = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&pEnumerator);
    if (FAILED(hr)) return hr;

    IMMDeviceCollection* pCollection = nullptr;
    hr = pEnumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &pCollection);
    if (FAILED(hr)) {
        pEnumerator->Release();
        return hr;
    }

    UINT count = 0;
    pCollection->GetCount(&count);

    std::wstring found_device_id = L"";
    bool found = false;

    for (UINT i = 0; i < count; i++) {
        IMMDevice* pDevice = nullptr;
        hr = pCollection->Item(i, &pDevice);
        if (SUCCEEDED(hr)) {
            IPropertyStore* pProps = nullptr;
            hr = pDevice->OpenPropertyStore(STGM_READ, &pProps);
            if (SUCCEEDED(hr)) {
                PROPVARIANT varName;
                PropVariantInit(&varName);
                hr = pProps->GetValue(PKEY_Device_FriendlyName, &varName);
                if (SUCCEEDED(hr) && varName.vt == VT_LPWSTR) {
                    std::wstring friendly_name = varName.pwszVal;
                    if (ContainsSubstring(friendly_name, name_substring)) {
                        LPWSTR pwszID = nullptr;
                        hr = pDevice->GetId(&pwszID);
                        if (SUCCEEDED(hr)) {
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
        if (found) break;
    }

    pCollection->Release();

    if (found) {
        IPolicyConfig* pPolicyConfig = nullptr;
        hr = CoCreateInstance(CLSID_PolicyConfigClient, NULL, CLSCTX_ALL, IID_IPolicyConfig, (LPVOID*)&pPolicyConfig);
        if (SUCCEEDED(hr)) {
            // Swap default playback routing for console, multimedia, and communications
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

// Get the friendly name of the current default audio playback endpoint
std::wstring GetCurrentDefaultAudioDeviceName() {
    std::wstring result = L"";
    IMMDeviceEnumerator* pEnumerator = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&pEnumerator);
    if (FAILED(hr)) return result;

    IMMDevice* pDefaultDevice = nullptr;
    hr = pEnumerator->GetDefaultAudioEndpoint(eRender, eConsole, &pDefaultDevice);
    if (SUCCEEDED(hr)) {
        IPropertyStore* pProps = nullptr;
        hr = pDefaultDevice->OpenPropertyStore(STGM_READ, &pProps);
        if (SUCCEEDED(hr)) {
            PROPVARIANT varName;
            PropVariantInit(&varName);
            hr = pProps->GetValue(PKEY_Device_FriendlyName, &varName);
            if (SUCCEEDED(hr) && varName.vt == VT_LPWSTR) {
                result = varName.pwszVal;
            }
            PropVariantClear(&varName);
            pProps->Release();
        }
        pDefaultDevice->Release();
    }
    pEnumerator->Release();
    return result;
}

// Poll the headset battery and connection state
struct PollResult {
    bool online = false;
    int battery_percent = 0;
    bool charging = false;
};

PollResult PollHeadset() {
    PollResult pr;
    try {
        auto headsets = headsetcontrol::discover();
        for (auto& headset : headsets) {
            // SteelSeries Arctis Nova 7/7X vendor ID
            if (headset.vendorId() == 0x1038) {
                // Device name starts with "SteelSeries Arctis Nova 7"
                if (headset.name().find("SteelSeries Arctis Nova 7") != std::string_view::npos) {
                    if (headset.supports(CAP_BATTERY_STATUS)) {
                        auto battery_res = headset.getBattery();
                        if (battery_res) {
                            pr.online = true;
                            pr.battery_percent = battery_res->level_percent;
                            pr.charging = (battery_res->status == BATTERY_CHARGING);
                            return pr;
                        }
                    }
                }
            }
        }
    } catch (...) {
        // Safe fallback to prevent crash on busy USB bus
    }
    return pr;
}

// Initialize system tray icon
void InitializeTrayIcon(HWND hWnd) {
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hWnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY_ICON;

    // Load compiled icon from application resources
    g_nid.hIcon = LoadIconW(g_hInstance, L"IDI_ICON1");
    if (!g_nid.hIcon) {
        g_nid.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    }

    wcsncpy_s(g_nid.szTip, L"Headset: Scanning...", _TRUNCATE);

    Shell_NotifyIconW(NIM_ADD, &g_nid);
}

// Update system tray icon tooltip text dynamically
void UpdateTrayIcon(HWND hWnd, bool online, int battery_percent, bool charging) {
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hWnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_TIP;

    std::wstring tip;
    if (online) {
        tip = L"Headset: " + std::to_wstring(battery_percent) + L"%";
        if (charging) {
            tip += L" (Charging)";
        }
    } else {
        tip = L"Headset: Off (Speakers Active)";
    }

    wcsncpy_s(g_nid.szTip, tip.c_str(), _TRUNCATE);

    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

// Cleanup system tray icon
void CleanupTrayIcon() {
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
}

// Evaluate status and automate Windows default audio routing
void PerformPollAndRoute(HWND hWnd) {
    PollResult pr = PollHeadset();

    g_headsetOnline = pr.online;
    g_batteryPercent = pr.battery_percent;
    g_charging = pr.charging;

    UpdateTrayIcon(hWnd, g_headsetOnline, g_batteryPercent, g_charging);

    RouteState desiredRoute = g_headsetOnline ? RouteState::Headset : RouteState::Speakers;
    std::wstring targetName = g_headsetOnline ? L"Headphones" : L"PreSonus Eris Sub 8BT";

    bool routeNeedsUpdate = false;

    if (g_currentRoute != desiredRoute) {
        routeNeedsUpdate = true;
    } else {
        // Query current Windows default to detect and adapt to manual user overrides
        std::wstring currentDefaultName = GetCurrentDefaultAudioDeviceName();
        if (!ContainsSubstring(currentDefaultName, targetName)) {
            routeNeedsUpdate = true;
        }
    }

    if (routeNeedsUpdate) {
        HRESULT hr = SetDefaultAudioDeviceByName(targetName);
        if (SUCCEEDED(hr)) {
            g_currentRoute = desiredRoute;
        } else {
            // Keep trying on subsequent polls if target device wasn't found/available
            g_currentRoute = RouteState::Unknown;
        }
    }
}

// Window Procedure
LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE:
        InitializeTrayIcon(hWnd);
        PerformPollAndRoute(hWnd);
        SetTimer(hWnd, 1, 5000, NULL);
        break;

    case WM_TIMER:
        if (wParam == 1) {
            PerformPollAndRoute(hWnd);
        }
        break;

    case WM_TRAY_ICON:
        if (lParam == WM_RBUTTONUP) {
            HMENU hMenu = CreatePopupMenu();
            if (hMenu) {
                std::wstring status_text;
                if (g_headsetOnline) {
                    status_text = L"Headset: " + std::to_wstring(g_batteryPercent) + L"%";
                    if (g_charging) {
                        status_text += L" (Charging)";
                    }
                } else {
                    status_text = L"Headset: Off (Speakers Active)";
                }

                AppendMenuW(hMenu, MF_STRING | MF_GRAYED | MF_DISABLED, 0, status_text.c_str());
                AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
                AppendMenuW(hMenu, MF_STRING, IDC_EXIT, L"Exit");

                POINT pt;
                GetCursorPos(&pt);

                SetForegroundWindow(hWnd);
                TrackPopupMenu(hMenu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hWnd, NULL);
                PostMessage(hWnd, WM_NULL, 0, 0);

                DestroyMenu(hMenu);
            }
        }
        break;

    case WM_COMMAND:
        if (LOWORD(wParam) == IDC_EXIT) {
            DestroyWindow(hWnd);
        }
        break;

    case WM_DESTROY:
        KillTimer(hWnd, 1);
        CleanupTrayIcon();
        PostQuitMessage(0);
        break;

    default:
        return DefWindowProcW(hWnd, message, wParam, lParam);
    }
    return 0;
}

// Application Entry Point
int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
    UNREFERENCED_PARAMETER(hPrevInstance);
    UNREFERENCED_PARAMETER(lpCmdLine);
    UNREFERENCED_PARAMETER(nCmdShow);

    g_hInstance = hInstance;

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) {
        return 1;
    }

    const wchar_t szClassName[] = L"AudioOSTrayClass";
    WNDCLASSEXW wc = { 0 };
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = szClassName;

    if (!RegisterClassExW(&wc)) {
        CoUninitialize();
        return 1;
    }

    HWND hWnd = CreateWindowExW(
        0,
        szClassName,
        L"AudioOS Tray Utility",
        0,
        0, 0, 0, 0,
        NULL,
        NULL,
        hInstance,
        NULL
    );

    if (!hWnd) {
        CoUninitialize();
        return 1;
    }

    // Standard message loop
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return (int)msg.wParam;
}
