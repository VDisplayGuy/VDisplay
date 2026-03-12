// VDisplay — Minimal IddCx virtual display driver
// Zero-overhead virtual monitor for streaming. Acquire frames, release immediately.
// Clones primary monitor EDID at runtime with randomized serial.
// Embedded HTTP control panel on port 51450.

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <algorithm>
#include <bugcodes.h>
#include <wudfwdm.h>
#include <wdf.h>
#include <IddCx.h>
#include <dxgi1_5.h>
#include <d3d11_2.h>
#include <avrt.h>
#include <wrl.h>

using Microsoft::WRL::ComPtr;

// ============================================================================
// Constants & types shared with WebServer.h
// ============================================================================

#define VD_MAX_MONITORS 4
#define VD_DEV_CACHE_MAX 8

struct VDDisplayInfo {
    int id; DWORD w, h, hz; UINT modeCount; bool active; char gpu[17];
};
struct VDGpuInfo {
    char name[128]; UINT64 vram; char luid[17];
};

int  VD_GetDisplays(VDDisplayInfo* out, int maxCount);
bool VD_AddDisplay(const BYTE* customEdid, DWORD customEdidSize);
bool VD_RemoveDisplay(int id);
bool VD_GetEdid(int id, BYTE* out, DWORD* outSize);
int  VD_GetGPUs(VDGpuInfo* out, int maxCount);
bool VD_SetMonitorGpu(int id, const char* luidHex);

#include "WebServer.h"

// ============================================================================
// LUID hex helpers
// ============================================================================

static void LuidToHex(LUID luid, char* out)
{
    snprintf(out, 17, "%08x%08x", (unsigned)luid.HighPart, (unsigned)luid.LowPart);
}

static LUID HexToLuid(const char* hex)
{
    LUID l = {};
    if (!hex || strlen(hex) < 16) return l;
    char hi[9] = {}, lo[9] = {};
    memcpy(hi, hex, 8);
    memcpy(lo, hex + 8, 8);
    l.HighPart = (LONG)strtoul(hi, nullptr, 16);
    l.LowPart  = (DWORD)strtoul(lo, nullptr, 16);
    return l;
}

static bool LuidIsZero(LUID l) { return l.LowPart == 0 && l.HighPart == 0; }
static bool LuidEqual(LUID a, LUID b) { return a.LowPart == b.LowPart && a.HighPart == b.HighPart; }

// ============================================================================
// Per-monitor WDF context
// ============================================================================

struct MonitorCtx { int slotId; };
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MonitorCtx, GetMonitorCtx);

// ============================================================================
// Monitor slot state
// ============================================================================

struct Mode { DWORD w, h, hz; };

struct MonitorSlot {
    bool            active;
    bool            serialInitialized;
    bool            cursorSetup;
    IDDCX_MONITOR   handle;
    BYTE            edid[256];
    DWORD           edidSize;
    BYTE            serial[4];
    BYTE            serialStr[13];
    BYTE            serialStrLen;
    GUID            containerId;
    Mode            modes[64];
    UINT            modeCount;
    DWORD           w, h, hz;           // native res from EDID DTD
    HANDLE          terminateEvent;
    HANDLE          swapThread;
    HANDLE          cursorEvent;
    LUID            preferredGpu;       // {0,0} = auto (best GPU)
    LUID            activeGpu;          // GPU actually in use
};

static MonitorSlot      g_Monitors[VD_MAX_MONITORS];
static CRITICAL_SECTION g_MonLock;
static IDDCX_ADAPTER    g_Adapter;
static BYTE             g_PrimaryEdid[256];
static DWORD            g_PrimaryEdidSize;
static LUID             g_BestGpu;

// ============================================================================
// D3D device cache — keyed by adapter LUID
// ============================================================================

struct DevCacheEntry {
    LUID                 luid;
    ComPtr<ID3D11Device> device;
    bool                 used;
};

static DevCacheEntry    g_DevCache[VD_DEV_CACHE_MAX];
static int              g_DevCacheCount;
static CRITICAL_SECTION g_DevCacheLock;

static ComPtr<ID3D11Device> DevCacheGet(LUID luid)
{
    EnterCriticalSection(&g_DevCacheLock);
    for (int i = 0; i < g_DevCacheCount; i++) {
        if (LuidEqual(g_DevCache[i].luid, luid) && g_DevCache[i].device) {
            // Validate device is still alive
            if (g_DevCache[i].device->GetDeviceRemovedReason() != S_OK) {
                g_DevCache[i].device.Reset();
                g_DevCache[i].used = false;
                LeaveCriticalSection(&g_DevCacheLock);
                return nullptr;
            }
            auto dev = g_DevCache[i].device;
            LeaveCriticalSection(&g_DevCacheLock);
            return dev;
        }
    }
    LeaveCriticalSection(&g_DevCacheLock);
    return nullptr;
}

static void DevCachePut(LUID luid, ComPtr<ID3D11Device> dev)
{
    EnterCriticalSection(&g_DevCacheLock);
    // Update existing or find empty slot
    for (int i = 0; i < g_DevCacheCount; i++) {
        if (LuidEqual(g_DevCache[i].luid, luid)) {
            g_DevCache[i].device = dev;
            g_DevCache[i].used = true;
            LeaveCriticalSection(&g_DevCacheLock);
            return;
        }
    }
    if (g_DevCacheCount < VD_DEV_CACHE_MAX) {
        g_DevCache[g_DevCacheCount].luid = luid;
        g_DevCache[g_DevCacheCount].device = dev;
        g_DevCache[g_DevCacheCount].used = true;
        g_DevCacheCount++;
    }
    LeaveCriticalSection(&g_DevCacheLock);
}

static ComPtr<ID3D11Device> CreateDeviceForLuid(LUID luid)
{
    ComPtr<ID3D11Device> dev = DevCacheGet(luid);
    if (dev) return dev;

    ComPtr<IDXGIFactory5> fac;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&fac)))) return nullptr;

    ComPtr<IDXGIAdapter1> adp;
    for (UINT i = 0; fac->EnumAdapters1(i, &adp) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 d;
        adp->GetDesc1(&d);
        if (LuidEqual(d.AdapterLuid, luid)) {
            D3D11CreateDevice(adp.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                D3D11_SDK_VERSION, &dev, nullptr, nullptr);
            break;
        }
        adp.Reset();
    }

    if (dev) DevCachePut(luid, dev);
    return dev;
}

// ============================================================================
// GPU enumeration
// ============================================================================

static LUID FindBestGpu()
{
    LUID best = {};
    SIZE_T bestVram = 0;
    ComPtr<IDXGIFactory5> fac;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&fac)))) return best;

    ComPtr<IDXGIAdapter1> adp;
    for (UINT i = 0; fac->EnumAdapters1(i, &adp) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 d;
        adp->GetDesc1(&d);
        if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            d.DedicatedVideoMemory > bestVram) {
            bestVram = d.DedicatedVideoMemory;
            best = d.AdapterLuid;
        }
        adp.Reset();
    }
    return best;
}

int VD_GetGPUs(VDGpuInfo* out, int maxCount)
{
    ComPtr<IDXGIFactory5> fac;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&fac)))) return 0;

    int n = 0;
    ComPtr<IDXGIAdapter1> adp;
    for (UINT i = 0; n < maxCount && fac->EnumAdapters1(i, &adp) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 d;
        adp->GetDesc1(&d);
        if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) { adp.Reset(); continue; }
        WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, out[n].name, sizeof(out[n].name), nullptr, nullptr);
        out[n].vram = (UINT64)d.DedicatedVideoMemory;
        LuidToHex(d.AdapterLuid, out[n].luid);
        n++;
        adp.Reset();
    }
    return n;
}

// ============================================================================
// EDID utilities
// ============================================================================

static BYTE RandChar(BYTE c)
{
    LARGE_INTEGER tick;
    QueryPerformanceCounter(&tick);
    DWORD r = (DWORD)(tick.QuadPart ^ (tick.QuadPart >> 16) ^ GetCurrentThreadId());
    if (c >= 'A' && c <= 'Z') return 'A' + (r % 26);
    if (c >= 'a' && c <= 'z') return 'a' + (r % 26);
    if (c >= '0' && c <= '9') return '0' + (r % 10);
    return c;
}

static void RandomizeEdidSerial(BYTE* edid)
{
    LARGE_INTEGER tick;
    QueryPerformanceCounter(&tick);
    DWORD rndSerial = (DWORD)(tick.QuadPart ^ (tick.QuadPart >> 17) ^
                              GetCurrentProcessId() ^ GetTickCount());
    if (rndSerial == 0) rndSerial = 0x12345678;
    edid[12] = (BYTE)(rndSerial);
    edid[13] = (BYTE)(rndSerial >> 8);
    edid[14] = (BYTE)(rndSerial >> 16);
    edid[15] = (BYTE)(rndSerial >> 24);

    for (int blk = 0; blk < 4; blk++) {
        int off = 54 + blk * 18;
        if (edid[off] == 0 && edid[off+1] == 0 && edid[off+3] == 0xFF) {
            for (int i = 0; i < 13; i++) {
                BYTE ch = edid[off + 5 + i];
                if (ch == 0x0A || ch == 0x00) break;
                Sleep(0);
                edid[off + 5 + i] = RandChar(ch);
            }
        }
    }
}

static void FixEdidChecksum(BYTE* edid, DWORD size)
{
    BYTE sum = 0;
    for (int i = 0; i < 127; i++) sum += edid[i];
    edid[127] = (BYTE)(256 - sum);
    if (size > 128) {
        for (DWORD blk = 1; blk < size / 128; blk++) {
            sum = 0;
            DWORD base = blk * 128;
            for (DWORD i = 0; i < 127; i++) sum += edid[base + i];
            edid[base + 127] = (BYTE)(256 - sum);
        }
    }
}

static bool ParseDTD(const BYTE* dtd, DWORD& w, DWORD& h, DWORD& hz)
{
    DWORD pixClk = (DWORD)dtd[0] | ((DWORD)dtd[1] << 8);
    if (pixClk == 0) return false;
    w = (DWORD)dtd[2] | (((DWORD)dtd[4] & 0xF0) << 4);
    DWORD hBlank = (DWORD)dtd[3] | (((DWORD)dtd[4] & 0x0F) << 8);
    h = (DWORD)dtd[5] | (((DWORD)dtd[7] & 0xF0) << 4);
    DWORD vBlank = (DWORD)dtd[6] | (((DWORD)dtd[7] & 0x0F) << 8);
    DWORD hTotal = w + hBlank;
    DWORD vTotal = h + vBlank;
    if (hTotal == 0 || vTotal == 0) return false;
    hz = ((UINT64)pixClk * 10000 + (hTotal * vTotal / 2)) / (hTotal * vTotal);
    if (hz == 0) hz = 60;
    return (w >= 640 && h >= 480);
}

// Build a comprehensive mode list: multiple resolutions x refresh rates.
// All modes are exposed upfront so Windows/Parsec/Moonlight can pick freely
// without needing to recreate the monitor (which causes blink + settings reset).
static void BuildAllModes(const BYTE* edid, Mode* modes, UINT* count, UINT maxModes = 64)
{
    DWORD nativeW = 1920, nativeH = 1080;
    DWORD dtdW, dtdH, dtdHz;
    if (ParseDTD(edid + 54, dtdW, dtdH, dtdHz)) {
        nativeW = dtdW; nativeH = dtdH;
    }

    static const DWORD rates[] = { 60, 75, 90, 100, 120, 144, 165, 180, 200, 240 };
    static const struct { DWORD w, h; } resolutions[] = {
        {1920, 1080}, {2560, 1440}, {3840, 2160},
        {1280,  720}, {1600,  900}, {2560, 1080}, {3440, 1440},
    };

    *count = 0;

    // Native resolution first (preferred), all refresh rates
    for (int r = 0; r < ARRAYSIZE(rates) && *count < maxModes; r++)
        modes[(*count)++] = { nativeW, nativeH, rates[r] };

    // Add common resolutions (skip if already native)
    for (int i = 0; i < ARRAYSIZE(resolutions) && *count < maxModes; i++) {
        if (resolutions[i].w == nativeW && resolutions[i].h == nativeH) continue;
        for (int r = 0; r < ARRAYSIZE(rates) && *count < maxModes; r++)
            modes[(*count)++] = { resolutions[i].w, resolutions[i].h, rates[r] };
    }
}

// ============================================================================
// Primary EDID discovery (registry, works in Session 0)
// ============================================================================

static bool IsVirtualHwid(const WCHAR* hwid)
{
    if (wcsncmp(hwid, L"URD", 3) == 0) return true;
    if (wcsncmp(hwid, L"MTT", 3) == 0) return true;
    if (wcsncmp(hwid, L"RDP", 3) == 0) return true;
    if (wcsncmp(hwid, L"TSH", 3) == 0) return true;
    if (wcsncmp(hwid, L"VID", 3) == 0) return true;
    if (wcsncmp(hwid, L"IDD", 3) == 0) return true;
    return false;
}

static bool FindPrimaryMonitorEdid()
{
    HKEY hDisplay;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
            L"SYSTEM\\CurrentControlSet\\Enum\\DISPLAY",
            0, KEY_READ, &hDisplay) != ERROR_SUCCESS)
        return false;

    WCHAR hwid[128];
    bool found = false;
    for (DWORD i = 0; !found && RegEnumKeyW(hDisplay, i, hwid, 128) == ERROR_SUCCESS; i++) {
        if (IsVirtualHwid(hwid)) continue;
        HKEY hHwid;
        if (RegOpenKeyExW(hDisplay, hwid, 0, KEY_READ, &hHwid) != ERROR_SUCCESS) continue;
        WCHAR instance[128];
        for (DWORD j = 0; !found && RegEnumKeyW(hHwid, j, instance, 128) == ERROR_SUCCESS; j++) {
            WCHAR dpPath[256];
            wsprintfW(dpPath, L"%s\\Device Parameters", instance);
            HKEY hDP;
            if (RegOpenKeyExW(hHwid, dpPath, 0, KEY_READ, &hDP) != ERROR_SUCCESS) continue;
            BYTE edidBuf[256];
            DWORD edidLen = sizeof(edidBuf), type = 0;
            if (RegQueryValueExW(hDP, L"EDID", nullptr, &type, edidBuf, &edidLen) == ERROR_SUCCESS
                && edidLen >= 128
                && edidBuf[0] == 0x00 && edidBuf[1] == 0xFF
                && edidBuf[6] == 0xFF && edidBuf[7] == 0x00) {
                memcpy(g_PrimaryEdid, edidBuf, edidLen);
                g_PrimaryEdidSize = edidLen;
                found = true;
            }
            RegCloseKey(hDP);
        }
        RegCloseKey(hHwid);
    }
    RegCloseKey(hDisplay);
    return found;
}

// Fallback EDID for headless systems: 1920x1080 native, 48-240Hz range,
// name "VDisplay". BuildAllModes adds 7 resolutions x 10 Hz = 70 modes.
static void GenerateFallbackEdid()
{
    static const BYTE fallback[128] = {
        0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
        0x56, 0x44, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x01, 0x24, 0x01, 0x03, 0x80, 0x34, 0x1D, 0x78,
        0x0A, 0xEE, 0x95, 0xA3, 0x54, 0x4C, 0x99, 0x26,
        0x0F, 0x50, 0x54, 0x21, 0x08, 0x00,
        0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
        0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
        // DTD: 1920x1080 @ 60Hz
        0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40,
        0x58, 0x2C, 0x45, 0x00, 0x09, 0x25, 0x21, 0x00,
        0x00, 0x1E,
        // Monitor name: "VDisplay"
        0x00, 0x00, 0x00, 0xFC, 0x00,
        'V','D','i','s','p','l','a','y',0x0A,0x20,0x20,0x20,0x20,
        // Range limits: 48-240 Hz, 30-160 kHz
        0x00, 0x00, 0x00, 0xFD, 0x00,
        0x30, 0xF0, 0x1E, 0xA0, 0x19,
        0x00, 0x0A, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        // Dummy descriptor
        0x00, 0x00, 0x00, 0x10, 0x00,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20,
        0x00, 0x00,
    };
    memcpy(g_PrimaryEdid, fallback, 128);
    g_PrimaryEdidSize = 128;
}

// ============================================================================
// Monitor slot helpers
// ============================================================================

// Prepare EDID for a slot: copy source EDID, ensure range limits cover
// all modes (48-240Hz), randomize serial on first creation.
static void PrepareSlotEdid(int id, const BYTE* srcEdid, DWORD srcEdidSize)
{
    MonitorSlot& m = g_Monitors[id];
    memcpy(m.edid, srcEdid, srcEdidSize);
    m.edidSize = srcEdidSize;

    // Parse native resolution from DTD for display purposes
    DWORD dtdW, dtdH, dtdHz;
    if (ParseDTD(m.edid + 54, dtdW, dtdH, dtdHz)) {
        m.w = dtdW; m.h = dtdH; m.hz = dtdHz;
    } else {
        m.w = 1920; m.h = 1080; m.hz = 60;
    }

    // Ensure range limits cover 48-240Hz for all exposed modes
    for (int blk = 0; blk < 4; blk++) {
        int off = 54 + blk * 18;
        if (m.edid[off] == 0 && m.edid[off+1] == 0 && m.edid[off+3] == 0xFD) {
            m.edid[off + 5] = 48;
            m.edid[off + 6] = 240;
            break;
        }
    }

    if (!m.serialInitialized) {
        RandomizeEdidSerial(m.edid);
        memcpy(m.serial, m.edid + 12, 4);
        m.serialStrLen = 0;
        for (int blk = 0; blk < 4; blk++) {
            int off = 54 + blk * 18;
            if (m.edid[off] == 0 && m.edid[off+1] == 0 && m.edid[off+3] == 0xFF) {
                for (int i = 0; i < 13; i++) {
                    m.serialStr[i] = m.edid[off + 5 + i];
                    if (m.edid[off + 5 + i] == 0x0A || m.edid[off + 5 + i] == 0x00) break;
                    m.serialStrLen = (BYTE)(i + 1);
                }
                break;
            }
        }
        CoCreateGuid(&m.containerId);
        m.serialInitialized = true;
    } else {
        memcpy(m.edid + 12, m.serial, 4);
        for (int blk = 0; blk < 4; blk++) {
            int off = 54 + blk * 18;
            if (m.edid[off] == 0 && m.edid[off+1] == 0 && m.edid[off+3] == 0xFF) {
                for (int i = 0; i < m.serialStrLen; i++)
                    m.edid[off + 5 + i] = m.serialStr[i];
                break;
            }
        }
    }

    FixEdidChecksum(m.edid, m.edidSize);
    BuildAllModes(m.edid, m.modes, &m.modeCount);
}

static void TeardownSlot(int id)
{
    MonitorSlot& m = g_Monitors[id];
    if (!m.active) return;

    if (m.terminateEvent) {
        SetEvent(m.terminateEvent);
        if (m.swapThread) {
            WaitForSingleObject(m.swapThread, INFINITE);
            CloseHandle(m.swapThread);
            m.swapThread = nullptr;
        }
        CloseHandle(m.terminateEvent);
        m.terminateEvent = nullptr;
    }

    if (m.cursorEvent) {
        CloseHandle(m.cursorEvent);
        m.cursorEvent = nullptr;
    }
    m.cursorSetup = false;

    // Do NOT call WdfObjectDelete on the monitor handle — the framework
    // owns it. Call IddCxMonitorDeparture to signal removal instead.
    if (m.handle) {
        IddCxMonitorDeparture(m.handle);
        m.handle = nullptr;
    }
    m.active = false;
}

// Forward declarations for IddCx callbacks
EVT_IDD_CX_ADAPTER_INIT_FINISHED                 EvtAdapterInitFinished;
EVT_IDD_CX_ADAPTER_COMMIT_MODES                  EvtAdapterCommitModes;
EVT_IDD_CX_PARSE_MONITOR_DESCRIPTION             EvtParseMonitorDesc;
EVT_IDD_CX_MONITOR_GET_DEFAULT_DESCRIPTION_MODES EvtGetDefaultModes;
EVT_IDD_CX_MONITOR_QUERY_TARGET_MODES            EvtQueryTargetModes;
EVT_IDD_CX_MONITOR_ASSIGN_SWAPCHAIN              EvtAssignSwapChain;
EVT_IDD_CX_MONITOR_UNASSIGN_SWAPCHAIN            EvtUnassignSwapChain;

static bool CreateSlotMonitor(int id)
{
    MonitorSlot& m = g_Monitors[id];

    IDDCX_MONITOR_INFO mi = {};
    mi.Size = sizeof(mi);
    mi.MonitorType = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI;
    mi.ConnectorIndex = (UINT)id;
    mi.MonitorDescription.Size = sizeof(mi.MonitorDescription);
    mi.MonitorDescription.Type = IDDCX_MONITOR_DESCRIPTION_TYPE_EDID;
    mi.MonitorDescription.DataSize = m.edidSize;
    mi.MonitorDescription.pData = m.edid;
    mi.MonitorContainerId = m.containerId;

    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, MonitorCtx);

    IDARG_IN_MONITORCREATE mc = {};
    mc.ObjectAttributes = &attr;
    mc.pMonitorInfo = &mi;

    IDARG_OUT_MONITORCREATE mco;
    NTSTATUS st = IddCxMonitorCreate(g_Adapter, &mc, &mco);
    if (!NT_SUCCESS(st)) return false;

    m.handle = mco.MonitorObject;
    GetMonitorCtx(m.handle)->slotId = id;

    IDARG_OUT_MONITORARRIVAL arrival;
    st = IddCxMonitorArrival(m.handle, &arrival);
    if (!NT_SUCCESS(st)) {
        WdfObjectDelete((WDFOBJECT)m.handle);
        m.handle = nullptr;
        return false;
    }

    m.active = true;
    return true;
}

// ============================================================================
// VD_* API (called by WebServer.h)
// ============================================================================

int VD_GetDisplays(VDDisplayInfo* out, int maxCount)
{
    EnterCriticalSection(&g_MonLock);
    int n = 0;
    for (int i = 0; i < VD_MAX_MONITORS && n < maxCount; i++) {
        if (g_Monitors[i].active) {
            out[n].id = i;
            out[n].w = g_Monitors[i].w;
            out[n].h = g_Monitors[i].h;
            out[n].hz = g_Monitors[i].hz;
            out[n].modeCount = g_Monitors[i].modeCount;
            out[n].active = true;
            LuidToHex(g_Monitors[i].activeGpu, out[n].gpu);
            n++;
        }
    }
    LeaveCriticalSection(&g_MonLock);
    return n;
}

bool VD_AddDisplay(const BYTE* customEdid, DWORD customEdidSize)
{
    EnterCriticalSection(&g_MonLock);
    int slot = -1;
    for (int i = 0; i < VD_MAX_MONITORS; i++) {
        if (!g_Monitors[i].active) { slot = i; break; }
    }
    if (slot < 0 || !g_Adapter) {
        LeaveCriticalSection(&g_MonLock);
        return false;
    }

    // Use custom EDID if provided and valid, otherwise clone primary/fallback
    if (customEdid && customEdidSize >= 128 && customEdidSize <= 256
        && customEdid[0] == 0x00 && customEdid[1] == 0xFF
        && customEdid[6] == 0xFF && customEdid[7] == 0x00) {
        PrepareSlotEdid(slot, customEdid, customEdidSize);
    } else {
        PrepareSlotEdid(slot, g_PrimaryEdid, g_PrimaryEdidSize);
    }

    bool ok = CreateSlotMonitor(slot);
    LeaveCriticalSection(&g_MonLock);
    return ok;
}

bool VD_RemoveDisplay(int id)
{
    EnterCriticalSection(&g_MonLock);
    if (id < 0 || id >= VD_MAX_MONITORS || !g_Monitors[id].active) {
        LeaveCriticalSection(&g_MonLock);
        return false;
    }
    TeardownSlot(id);
    g_Monitors[id].serialInitialized = false;
    LeaveCriticalSection(&g_MonLock);
    return true;
}

bool VD_GetEdid(int id, BYTE* out, DWORD* outSize)
{
    EnterCriticalSection(&g_MonLock);
    if (id < 0 || id >= VD_MAX_MONITORS || !g_Monitors[id].active) {
        LeaveCriticalSection(&g_MonLock);
        return false;
    }
    memcpy(out, g_Monitors[id].edid, g_Monitors[id].edidSize);
    *outSize = g_Monitors[id].edidSize;
    LeaveCriticalSection(&g_MonLock);
    return true;
}

bool VD_SetMonitorGpu(int id, const char* luidHex)
{
    LUID luid = HexToLuid(luidHex);

    EnterCriticalSection(&g_MonLock);
    if (id < 0 || id >= VD_MAX_MONITORS || !g_Monitors[id].active) {
        LeaveCriticalSection(&g_MonLock);
        return false;
    }
    g_Monitors[id].preferredGpu = luid;
    LeaveCriticalSection(&g_MonLock);
    return true;
}

// ============================================================================
// Signal info helper
// ============================================================================

static void FillSignal(DISPLAYCONFIG_VIDEO_SIGNAL_INFO& s, DWORD w, DWORD h, DWORD hz, bool isMonitorMode)
{
    s.totalSize.cx = s.activeSize.cx = w;
    s.totalSize.cy = s.activeSize.cy = h;
    s.AdditionalSignalInfo.vSyncFreqDivider = isMonitorMode ? 0 : 1;
    s.AdditionalSignalInfo.videoStandard = 255;
    s.vSyncFreq.Numerator   = hz;
    s.vSyncFreq.Denominator = 1;
    s.hSyncFreq.Numerator   = hz * h;
    s.hSyncFreq.Denominator = 1;
    s.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
    s.pixelRate = (UINT64)hz * w * h;
}

// ============================================================================
// Swap chain thread — THE HOT PATH
// ============================================================================

struct SwapThreadArgs {
    IDDCX_SWAPCHAIN hSwapChain;
    HANDLE          hAvailableBuffer;
    LUID            renderLuid;
    LUID            preferredGpu;
    HANDLE          hTerminate;
    int             slotId;
};

static DWORD CALLBACK SwapChainThread(LPVOID arg)
{
    auto* a = static_cast<SwapThreadArgs*>(arg);
    IDDCX_SWAPCHAIN sc   = a->hSwapChain;
    HANDLE hBuf          = a->hAvailableBuffer;
    LUID   renderLuid    = a->renderLuid;
    LUID   preferredGpu  = a->preferredGpu;
    HANDLE hTerm         = a->hTerminate;
    int    slotId        = a->slotId;
    delete a;

    DWORD taskIdx = 0;
    HANDLE hAvrt = AvSetMmThreadCharacteristicsW(L"DisplayPostProcessing", &taskIdx);

    // Resolve device: preferred GPU > system-assigned LUID > default hardware
    LUID targetLuid = (!LuidIsZero(preferredGpu)) ? preferredGpu : renderLuid;
    ComPtr<ID3D11Device> dev = CreateDeviceForLuid(targetLuid);

    if (!dev && !LuidEqual(targetLuid, renderLuid))
        dev = CreateDeviceForLuid(renderLuid);

    if (!dev) {
        D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
            D3D11_SDK_VERSION, &dev, nullptr, nullptr);
    }
    if (!dev) {
        if (hAvrt) AvRevertMmThreadCharacteristics(hAvrt);
        return 1;
    }

    // Record which GPU we ended up using
    {
        ComPtr<IDXGIDevice> dxgiDev;
        if (SUCCEEDED(dev.As(&dxgiDev))) {
            ComPtr<IDXGIAdapter> adp;
            if (SUCCEEDED(dxgiDev->GetAdapter(&adp))) {
                DXGI_ADAPTER_DESC desc;
                if (SUCCEEDED(adp->GetDesc(&desc)))
                    g_Monitors[slotId].activeGpu = desc.AdapterLuid;
            }
        }
    }

    ComPtr<IDXGIDevice> dxgi;
    dev.As(&dxgi);
    IDARG_IN_SWAPCHAINSETDEVICE sd = {};
    sd.pDevice = dxgi.Get();
    IddCxSwapChainSetDevice(sc, &sd);

    HANDLE waits[] = { hBuf, hTerm };
    for (;;)
    {
        // Check terminate on EVERY iteration — critical for clean shutdown.
        // Without this, if frames keep flowing (DWM renders continuously),
        // the thread never exits and TeardownSlot's wait times out.
        if (WaitForSingleObject(hTerm, 0) == WAIT_OBJECT_0) break;

        IDARG_OUT_RELEASEANDACQUIREBUFFER out = {};
        HRESULT hr = IddCxSwapChainReleaseAndAcquireBuffer(sc, &out);

        // Retry on transient GPU access loss (hotplug, driver reset)
        if (hr == DXGI_ERROR_ACCESS_LOST) {
            bool recovered = false;
            for (int retry = 0; retry < 5; retry++) {
                Sleep(1 << retry); // 1, 2, 4, 8, 16ms exponential backoff
                if (WaitForSingleObject(hTerm, 0) == WAIT_OBJECT_0) goto done;
                out = {};
                hr = IddCxSwapChainReleaseAndAcquireBuffer(sc, &out);
                if (hr != DXGI_ERROR_ACCESS_LOST) { recovered = true; break; }
            }
            if (!recovered) break;
        }

        if (hr == E_PENDING) {
            DWORD r = WaitForMultipleObjects(2, waits, FALSE, 17);
            if (r == WAIT_OBJECT_0 + 1) break;
            continue;
        }
        if (FAILED(hr)) break;

        if (out.MetaData.pSurface) out.MetaData.pSurface->Release();
        hr = IddCxSwapChainFinishedProcessingFrame(sc);
        if (FAILED(hr)) break;
    }

done:
    if (hAvrt) AvRevertMmThreadCharacteristics(hAvrt);
    // Delete swapchain from the processing thread — this is what both the
    // Microsoft IddCx sample and VDD do. The comment from the MS sample:
    // "Always delete the swap-chain object when processing loop terminates
    //  in order to kick the system to provide a new swap-chain if necessary."
    WdfObjectDelete((WDFOBJECT)sc);
    return 0;
}

// ============================================================================
// IddCx callbacks
// ============================================================================

EVT_WDF_DRIVER_DEVICE_ADD   EvtDeviceAdd;
EVT_WDF_DEVICE_D0_ENTRY     EvtD0Entry;

extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT pObj, PUNICODE_STRING pReg)
{
    InitializeCriticalSection(&g_MonLock);
    InitializeCriticalSection(&g_DevCacheLock);
    memset(g_Monitors, 0, sizeof(g_Monitors));
    memset(g_DevCache, 0, sizeof(g_DevCache));
    g_DevCacheCount = 0;

    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(pObj, pReg, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}

NTSTATUS EvtDeviceAdd(WDFDRIVER, PWDFDEVICE_INIT pInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceD0Entry = EvtD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(pInit, &pnp);

    IDD_CX_CLIENT_CONFIG idd;
    IDD_CX_CLIENT_CONFIG_INIT(&idd);
    idd.EvtIddCxAdapterInitFinished              = EvtAdapterInitFinished;
    idd.EvtIddCxAdapterCommitModes               = EvtAdapterCommitModes;
    idd.EvtIddCxParseMonitorDescription           = EvtParseMonitorDesc;
    idd.EvtIddCxMonitorGetDefaultDescriptionModes = EvtGetDefaultModes;
    idd.EvtIddCxMonitorQueryTargetModes           = EvtQueryTargetModes;
    idd.EvtIddCxMonitorAssignSwapChain            = EvtAssignSwapChain;
    idd.EvtIddCxMonitorUnassignSwapChain          = EvtUnassignSwapChain;

    NTSTATUS st = IddCxDeviceInitConfig(pInit, &idd);
    if (!NT_SUCCESS(st)) return st;

    WDFDEVICE dev;
    st = WdfDeviceCreate(&pInit, WDF_NO_OBJECT_ATTRIBUTES, &dev);
    if (!NT_SUCCESS(st)) return st;

    return IddCxDeviceInitialize(dev);
}

NTSTATUS EvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE)
{
    if (!FindPrimaryMonitorEdid())
        GenerateFallbackEdid();

    g_BestGpu = FindBestGpu();

    IDDCX_ADAPTER_CAPS caps = {};
    caps.Size = sizeof(caps);
    caps.MaxMonitorsSupported = VD_MAX_MONITORS;
    caps.EndPointDiagnostics.Size = sizeof(caps.EndPointDiagnostics);
    caps.EndPointDiagnostics.GammaSupport = IDDCX_FEATURE_IMPLEMENTATION_NONE;
    caps.EndPointDiagnostics.TransmissionType = IDDCX_TRANSMISSION_TYPE_WIRED_OTHER;
    static IDDCX_ENDPOINT_VERSION ver = {};
    ver.Size = sizeof(ver);
    ver.MajorVer = 1;
    ver.MinorVer = 0;
    caps.EndPointDiagnostics.pFirmwareVersion         = &ver;
    caps.EndPointDiagnostics.pHardwareVersion          = &ver;
    caps.EndPointDiagnostics.pEndPointFriendlyName     = L"VDisplay";
    caps.EndPointDiagnostics.pEndPointManufacturerName = L"VDisplay";
    caps.EndPointDiagnostics.pEndPointModelName        = L"VDisplay";

    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);

    IDARG_IN_ADAPTER_INIT ai = {};
    ai.WdfDevice = Device;
    ai.pCaps = &caps;
    ai.ObjectAttributes = &attr;

    IDARG_OUT_ADAPTER_INIT ao;
    NTSTATUS st = IddCxAdapterInitAsync(&ai, &ao);
    if (NT_SUCCESS(st)) g_Adapter = ao.AdapterObject;
    return st;
}

NTSTATUS EvtAdapterInitFinished(IDDCX_ADAPTER, const IDARG_IN_ADAPTER_INIT_FINISHED* pIn)
{
    if (!NT_SUCCESS(pIn->AdapterInitStatus)) return pIn->AdapterInitStatus;

    // Create monitor 0 — 1:1 clone of primary (or fallback if headless)
    EnterCriticalSection(&g_MonLock);
    PrepareSlotEdid(0, g_PrimaryEdid, g_PrimaryEdidSize);
    CreateSlotMonitor(0);
    LeaveCriticalSection(&g_MonLock);

    VD_WebServerStart();

    return STATUS_SUCCESS;
}

NTSTATUS EvtAdapterCommitModes(IDDCX_ADAPTER, const IDARG_IN_COMMITMODES*)
{
    return STATUS_SUCCESS;
}

NTSTATUS EvtParseMonitorDesc(const IDARG_IN_PARSEMONITORDESCRIPTION* pIn,
                             IDARG_OUT_PARSEMONITORDESCRIPTION* pOut)
{
    const BYTE* edid = (const BYTE*)pIn->MonitorDescription.pData;
    Mode modes[64];
    UINT modeCount = 0;
    BuildAllModes(edid, modes, &modeCount);

    pOut->MonitorModeBufferOutputCount = modeCount;
    pOut->PreferredMonitorModeIdx = 0;
    if (pIn->MonitorModeBufferInputCount == 0) return STATUS_SUCCESS;

    UINT n = std::min(pIn->MonitorModeBufferInputCount, modeCount);
    for (UINT i = 0; i < n; i++) {
        pIn->pMonitorModes[i].Size = sizeof(IDDCX_MONITOR_MODE);
        pIn->pMonitorModes[i].Origin = IDDCX_MONITOR_MODE_ORIGIN_MONITORDESCRIPTOR;
        FillSignal(pIn->pMonitorModes[i].MonitorVideoSignalInfo,
                   modes[i].w, modes[i].h, modes[i].hz, true);
    }
    pOut->MonitorModeBufferOutputCount = n;
    return STATUS_SUCCESS;
}

NTSTATUS EvtGetDefaultModes(IDDCX_MONITOR Monitor,
                            const IDARG_IN_GETDEFAULTDESCRIPTIONMODES* pIn,
                            IDARG_OUT_GETDEFAULTDESCRIPTIONMODES* pOut)
{
    int id = GetMonitorCtx(Monitor)->slotId;
    MonitorSlot& m = g_Monitors[id];

    pOut->DefaultMonitorModeBufferOutputCount = m.modeCount;
    pOut->PreferredMonitorModeIdx = 0;
    if (pIn->DefaultMonitorModeBufferInputCount == 0) return STATUS_SUCCESS;

    UINT n = std::min(pIn->DefaultMonitorModeBufferInputCount, m.modeCount);
    for (UINT i = 0; i < n; i++) {
        pIn->pDefaultMonitorModes[i].Size = sizeof(IDDCX_MONITOR_MODE);
        pIn->pDefaultMonitorModes[i].Origin = IDDCX_MONITOR_MODE_ORIGIN_DRIVER;
        FillSignal(pIn->pDefaultMonitorModes[i].MonitorVideoSignalInfo,
                   m.modes[i].w, m.modes[i].h, m.modes[i].hz, true);
    }
    pOut->DefaultMonitorModeBufferOutputCount = n;
    return STATUS_SUCCESS;
}

NTSTATUS EvtQueryTargetModes(IDDCX_MONITOR Monitor,
                             const IDARG_IN_QUERYTARGETMODES* pIn,
                             IDARG_OUT_QUERYTARGETMODES* pOut)
{
    int id = GetMonitorCtx(Monitor)->slotId;
    MonitorSlot& m = g_Monitors[id];

    pOut->TargetModeBufferOutputCount = m.modeCount;
    if (pIn->TargetModeBufferInputCount == 0) return STATUS_SUCCESS;

    UINT n = std::min(pIn->TargetModeBufferInputCount, m.modeCount);
    for (UINT i = 0; i < n; i++) {
        pIn->pTargetModes[i].Size = sizeof(IDDCX_TARGET_MODE);
        FillSignal(pIn->pTargetModes[i].TargetVideoSignalInfo.targetVideoSignalInfo,
                   m.modes[i].w, m.modes[i].h, m.modes[i].hz, false);
    }
    pOut->TargetModeBufferOutputCount = n;
    return STATUS_SUCCESS;
}

NTSTATUS EvtAssignSwapChain(IDDCX_MONITOR Monitor, const IDARG_IN_SETSWAPCHAIN* pIn)
{
    int id = GetMonitorCtx(Monitor)->slotId;
    MonitorSlot& m = g_Monitors[id];

    // Teardown previous swapchain thread
    if (m.terminateEvent) {
        SetEvent(m.terminateEvent);
        if (m.swapThread) { WaitForSingleObject(m.swapThread, 5000); CloseHandle(m.swapThread); }
        CloseHandle(m.terminateEvent);
    }

    // Setup hardware cursor (once per monitor lifetime)
    if (!m.cursorSetup) {
        if (m.cursorEvent) { CloseHandle(m.cursorEvent); m.cursorEvent = nullptr; }
        m.cursorEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);

        IDDCX_CURSOR_CAPS cursorCaps = {};
        cursorCaps.Size = sizeof(cursorCaps);
        cursorCaps.AlphaCursorSupport = TRUE;
        cursorCaps.MaxX = 128;
        cursorCaps.MaxY = 128;
        cursorCaps.ColorXorCursorSupport = IDDCX_XOR_CURSOR_SUPPORT_FULL;

        IDARG_IN_SETUP_HWCURSOR hwc = {};
        hwc.CursorInfo = cursorCaps;
        hwc.hNewCursorDataAvailable = m.cursorEvent;

        NTSTATUS st = IddCxMonitorSetupHardwareCursor(Monitor, &hwc);
        m.cursorSetup = NT_SUCCESS(st);
    }

    // Determine which GPU to use
    LUID preferred = m.preferredGpu;
    if (LuidIsZero(preferred)) preferred = g_BestGpu;

    m.terminateEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
    auto* args = new SwapThreadArgs{
        pIn->hSwapChain, pIn->hNextSurfaceAvailable,
        pIn->RenderAdapterLuid, preferred, m.terminateEvent, id
    };
    m.swapThread = CreateThread(nullptr, 0, SwapChainThread, args, 0, nullptr);

    return STATUS_SUCCESS;
}

NTSTATUS EvtUnassignSwapChain(IDDCX_MONITOR Monitor)
{
    int id = GetMonitorCtx(Monitor)->slotId;
    MonitorSlot& m = g_Monitors[id];

    if (m.terminateEvent) {
        SetEvent(m.terminateEvent);
        if (m.swapThread) { WaitForSingleObject(m.swapThread, INFINITE); CloseHandle(m.swapThread); }
        CloseHandle(m.terminateEvent);
        m.terminateEvent = nullptr;
        m.swapThread = nullptr;
    }
    return STATUS_SUCCESS;
}
