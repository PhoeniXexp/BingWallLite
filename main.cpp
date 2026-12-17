#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <winhttp.h>
#include <wincodec.h>
#include <winrt/Windows.Data.Json.h>
#include <filesystem>
#include <fstream>
#include <vector>
#include <algorithm>
#include <ctime>
namespace fs = std::filesystem;
using namespace std;
using winrt::check_hresult;
fs::path root, exe, ini, state;
wstring market;
int keep, interval;
bool uhd;

void require(bool ok, const char *why)
{
    if (!ok)
        throw runtime_error(why);
}
wstring readValue(const fs::path &file, const wchar_t *key, const wchar_t *fallback = L"")
{
    wchar_t buf[512]{};
    GetPrivateProfileStringW(L"General", key, fallback, buf, 512, file.c_str());
    return buf;
}
void config()
{
    market = readValue(ini, L"Market", L"ru-RU");
    if (market.size() != 5 || market[2] != '-' ||
        market.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-") != wstring::npos)
        market = L"ru-RU";
    keep = clamp(_wtoi(readValue(ini, L"KeepImages", L"7").c_str()), 1, 365);
    interval = clamp(_wtoi(readValue(ini, L"RetryMinutes", L"30").c_str()), 5, 180);
    uhd = readValue(ini, L"Resolution", L"UHD") == L"UHD";
}
wstring today()
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t s[32];
    swprintf_s(s, L"%04d%02d%02d", t.wYear, t.wMonth, t.wDay);
    return s;
}
void logError(const char *msg)
{
    auto p = root / L"errors.log";
    error_code ec;
    if (fs::file_size(p, ec) > 102400 && !ec)
        ofstream{p};
    ofstream(p, ios::app) << time(nullptr) << " " << msg << "\n";
}
struct Http
{
    HINTERNET h;
    Http(HINTERNET v) : h(v)
    {
        require(h != nullptr, "WinHTTP handle");
    }
    ~Http()
    {
        WinHttpCloseHandle(h);
    }
};
vector<BYTE> getData(const wstring &path, size_t limit)
{
    Http session(WinHttpOpen(L"BingWallLite/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0));
    WinHttpSetTimeouts(session.h, 5000, 7000, 10000, 15000);
    Http host(WinHttpConnect(session.h, L"www.bing.com", 443, 0));
    Http request(WinHttpOpenRequest(host.h, L"GET", path.c_str(), nullptr, nullptr, nullptr,
                                    WINHTTP_FLAG_SECURE | WINHTTP_FLAG_REFRESH));
    require(WinHttpSendRequest(request.h, nullptr, 0, nullptr, 0, 0, 0) &&
                WinHttpReceiveResponse(request.h, nullptr),
            "Bing connection");
    DWORD code = 0, n = sizeof code;
    WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &n,
                        nullptr);
    require(code == 200, "HTTP status");
    vector<BYTE> data;
    BYTE buf[32768];
    for (;;)
    {
        require(WinHttpReadData(request.h, buf, sizeof buf, &n), "HTTP read");
        if (!n)
            break;
        require(data.size() + n <= limit, "response size");
        data.insert(data.end(), buf, buf + n);
    }
    require(!data.empty(), "empty response");
    return data;
}
void validate(vector<BYTE> &data)
{
    require(data.size() > 4 && data[0] == 255 && data[1] == 216 && data[data.size() - 2] == 255 &&
                data.back() == 217,
            "JPEG boundaries");
    winrt::com_ptr<IWICImagingFactory> f;
    check_hresult(
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(f.put())));
    winrt::com_ptr<IWICStream> s;
    check_hresult(f->CreateStream(s.put()));
    check_hresult(s->InitializeFromMemory(data.data(), DWORD(data.size())));
    winrt::com_ptr<IWICBitmapDecoder> d;
    check_hresult(f->CreateDecoderFromStream(s.get(), nullptr, WICDecodeMetadataCacheOnDemand, d.put()));
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    check_hresult(d->GetFrame(0, frame.put()));
    UINT w, h;
    check_hresult(frame->GetSize(&w, &h));
    require(w >= 1280 && h >= 720 && w <= 8192 && h <= 4320, "image dimensions");
    vector<BYTE> row(w * 4);
    for (UINT y = 0; y < h; ++y)
    {
        WICRect rect{0, int(y), int(w), 1};
        check_hresult(frame->CopyPixels(&rect, w * 4, w * 4, row.data()));
    }
}
void save(const fs::path &path, const vector<BYTE> &data)
{
    auto tmp = path;
    tmp += L".part";
    ofstream out(tmp, ios::binary);
    out.write((const char *)data.data(), data.size());
    out.close();
    require(out.good() &&
                MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH),
            "save file");
}
void prune(const fs::path &folder, const fs::path &current)
{
    vector<fs::path> files;
    for (auto &e : fs::directory_iterator(folder))
    {
        auto p = e.path();
        auto name = p.filename().wstring();
        if (p != current && name.size() == 16 && name.starts_with(L"BWL-") && name.ends_with(L".jpg") &&
            name.substr(4, 8).find_first_not_of(L"0123456789") == wstring::npos && e.is_regular_file())
            files.push_back(p);
    }
    sort(files.rbegin(), files.rend());
    for (size_t i = keep - 1; i < files.size(); ++i)
        fs::remove(files[i]);
}
fs::path desktopImage()
{
    wchar_t path[32768]{};
    require(SystemParametersInfoW(SPI_GETDESKWALLPAPER, ARRAYSIZE(path), path, 0), "read wallpaper");
    return path;
}

void setDesktopImage(const fs::path &path)
{
    require(SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, const_cast<wchar_t *>(path.c_str()),
                                  SPIF_UPDATEINIFILE | SPIF_SENDCHANGE), "set wallpaper");
}

bool samePath(const fs::path &a, const fs::path &b)
{
    return _wcsicmp(a.c_str(), b.c_str()) == 0;
}

void writeState(const wchar_t *key, const wchar_t *value)
{
    require(WritePrivateProfileStringW(L"General", key, value, state.c_str()), "save state");
}

// Capture once per installation, never infer a previous image from Windows history.
void captureOriginal()
{
    if (!readValue(state, L"Original").empty())
        return;
    auto current = desktopImage();
    if (samePath(current.parent_path(), root / L"Wallpapers"))
    {
        writeState(L"Original", L"unknown");
        return;
    }
    if (current.empty())
    {
        writeState(L"Original", L"empty");
        return;
    }
    auto ext = current.extension().wstring();
    if (ext.size() > 12 || ext.find_first_not_of(L".abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != wstring::npos)
        ext.clear();
    auto backup = root / (L"Original" + ext);
    if (!samePath(current, backup))
        fs::copy_file(current, backup, fs::copy_options::overwrite_existing);
    writeState(L"Original", backup.filename().c_str());
}

void restoreOriginal()
{
    const auto original = readValue(state, L"Original");
    const auto last = readValue(state, L"Applied");
    if (!original.empty() && original != L"unknown" && !last.empty() &&
        samePath(desktopImage(), root / L"Wallpapers" / last))
    {
        if (original == L"empty")
            setDesktopImage({});
        else
        {
            require(original.starts_with(L"Original") && fs::path(original).filename() == original &&
                    fs::is_regular_file(root / original), "missing original wallpaper");
            setDesktopImage(root / original);
        }
    }
    writeState(L"Key", nullptr);
    writeState(L"Applied", nullptr);
    writeState(L"Original", nullptr);
}

int update(bool force, bool probe)
{
    winrt::init_apartment();
    auto raw = getData(L"/HPImageArchive.aspx?format=js&idx=0&n=1&mkt=" + market, 262144);
    auto item = winrt::Windows::Data::Json::JsonObject::Parse(
                    winrt::to_hstring(string_view((char *)raw.data(), raw.size())))
                    .GetNamedArray(L"images")
                    .GetObjectAt(0);
    wstring date = item.GetNamedString(L"startdate").c_str(), base = item.GetNamedString(L"urlbase").c_str();
    require(date.size() == 8 && date.find_first_not_of(L"0123456789") == wstring::npos &&
                base.starts_with(L"/th?id=OHR."),
            "Bing metadata");
    auto folder = root / L"Wallpapers";
    auto file = folder / (L"BWL-" + date + L".jpg");
    wstring key = market + (uhd ? L"-UHD" : L"-HD") + base;
    if (!force && !probe && readValue(state, L"Key") == key && fs::exists(file))
        return date >= today() ? 0 : 2;
    vector<wstring> urls;
    if (uhd)
        for (auto suffix : {L"_UHD.jpg", L"_2560x1440.jpg"})
            urls.push_back(base + suffix);
    urls.push_back(base + L"_1920x1080.jpg");
    urls.emplace_back(item.GetNamedString(L"url").c_str());
    for (auto &url : urls)
    {
        vector<BYTE> bytes;
        try
        {
            bytes = getData(url, 25000000);
            validate(bytes);
        }
        catch (...)
        {
            if (url == urls.back())
                throw;
            continue;
        }
        if (probe)
        {
            save(root / L"preview.jpg", bytes);
            return 0;
        }
        fs::create_directories(folder);
        captureOriginal();
        save(file, bytes);
        setDesktopImage(file);
        writeState(L"Applied", file.filename().c_str());
        writeState(L"Key", key.c_str());
        prune(folder, file);
        return date >= today() ? 0 : 2;
    }
    return 1;
}

constexpr wchar_t runKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
wstring command(wstring arg)
{
    return L"\"" + exe.wstring() + L"\" " + arg;
}
PROCESS_INFORMATION launch(wstring arg)
{
    auto cmd = command(arg);
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    require(CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                           exe.parent_path().c_str(), &si, &pi),
            "launch");
    CloseHandle(pi.hThread);
    return pi;
}
void autorun(bool enable)
{
    auto cmd = command(L"--start");
    if (enable)
    {
        require(RegSetKeyValueW(HKEY_CURRENT_USER, runKey, L"BingWallLite", REG_SZ, cmd.c_str(),
                                DWORD((cmd.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS,
                "autorun");
    }
    else
    {
        auto r = RegDeleteKeyValueW(HKEY_CURRENT_USER, runKey, L"BingWallLite");
        require(!r || r == ERROR_FILE_NOT_FOUND, "remove autorun");
    }
}
const wchar_t *names[] = {L"Local\\BingWallLite.Stop", L"Local\\BingWallLite.Update",
                          L"Local\\BingWallLite.Force", L"Local\\BingWallLite.Reload"};
HANDLE wake;
void CALLBACK networkChanged(void *, PMIB_UNICASTIPADDRESS_ROW, MIB_NOTIFICATION_TYPE type)
{
    if (type == MibAddInstance)
        SetEvent(wake);
}
LRESULT CALLBACK windowProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_TIMECHANGE || (m == WM_POWERBROADCAST && w == PBT_APMRESUMEAUTOMATIC))
        SetEvent(wake);
    return DefWindowProcW(h, m, w, l);
}
time_t tomorrow()
{
    time_t now = time(nullptr);
    tm t{};
    localtime_s(&t, &now);
    ++t.tm_mday;
    t.tm_hour = 0;
    t.tm_min = 5;
    t.tm_sec = 0;
    t.tm_isdst = -1;
    return mktime(&t);
}
int broker()
{
    HANDLE lock = CreateMutexW(nullptr, FALSE, L"Local\\BingWallLite.Broker");
    if (!lock || GetLastError() == ERROR_ALREADY_EXISTS)
        return 3;
    HANDLE events[6]{};
    for (int i = 0; i < 4; i++)
    {
        events[i] = CreateEventW(nullptr, FALSE, FALSE, names[i]);
        require(events[i] != nullptr, "event");
    }
    wake = events[4] = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE notify = nullptr;
    NotifyUnicastIpAddressChange(AF_UNSPEC, networkChanged, nullptr, FALSE, &notify);
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = windowProc;
    wc.lpszClassName = L"BingWallLiteWindow";
    RegisterClassW(&wc);
    HWND window =
        CreateWindowW(wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
    require(window != nullptr, "notification window");
    bool force = false, pending = true, failed = false;
    time_t due = 0;
    ULONGLONG deadline = 0;
    wstring lastDay = today();
    for (;;)
    {
        auto now = time(nullptr);
        if (!events[5] && (pending || now >= due))
        {
            events[5] = launch(force ? L"--worker-force" : L"--worker").hProcess;
            deadline = GetTickCount64() + 120000;
            pending = force = false;
            lastDay = today();
        }
        DWORD count = events[5] ? 6 : 5;
        auto tick = GetTickCount64();
        DWORD timeout = events[5] ? DWORD(deadline > tick ? deadline - tick : 0)
                                  : DWORD(clamp<time_t>(due - now, 0, 90000) * 1000);
        DWORD r = MsgWaitForMultipleObjects(count, events, FALSE, timeout, QS_ALLINPUT);
        if (r == WAIT_FAILED)
            throw runtime_error("wait");
        if (r == count)
        {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
                DispatchMessageW(&msg);
        }
        else if (r == 0)
        {
            if (events[5] && WaitForSingleObject(events[5], 3000) == WAIT_TIMEOUT)
            {
                TerminateProcess(events[5], 1);
                WaitForSingleObject(events[5], INFINITE);
            }
            break;
        }
        else if (r == WAIT_TIMEOUT)
        {
            if (events[5])
                TerminateProcess(events[5], 1);
        }
        else if (r == 5)
        {
            DWORD result = 1;
            GetExitCodeProcess(events[5], &result);
            CloseHandle(events[5]);
            events[5] = nullptr;
            failed = result != 0 && result != 2;
            due = result ? time(nullptr) + 60 * interval : tomorrow();
        }
        else if (r == 4)
        {
            if (!events[5] && (failed || today() != lastDay || time(nullptr) >= due))
                pending = true;
        }
        else
        {
            if (r == 3)
                config();
            if (r == 2)
                force = true;
            pending = true;
        }
    }
    if (notify)
        CancelMibChangeNotify2(notify);
    DestroyWindow(window);
    return 0;
}
static int showHelp()
{
    constexpr wchar_t help[] = LR"(BingWallLite.exe [команда]

Без аргументов запускается --start. Если config.ini отсутствует,
используются ru-RU, UHD, 7 снимков и повтор через 30 минут.

  --help, -h, /?  Показать справку
  --start         Запустить до выхода из Windows
  --stop          Остановить без изменения автозагрузки
  --restart       Перезапустить
  --status        Код выхода 0 — работает, 3 — остановлен
  --install       Включить автозагрузку, создать недостающий конфиг и запустить
  --uninstall     Отключить автозагрузку, остановить и вернуть прежний фон
  --update        Проверить наличие нового снимка
  --force         Повторно скачать и применить снимок
  --reload        Перечитать настройки и проверить обновления
  --probe         Скачать и проверить preview.jpg без смены фона

Настройки и данные в %LOCALAPPDATA%\BingWallLite
)";
    // Preserve redirected stdout before attaching to the caller's console.
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE || GetFileType(out) == FILE_TYPE_UNKNOWN)
    {
        AttachConsole(ATTACH_PARENT_PROCESS);
        out = GetStdHandle(STD_OUTPUT_HANDLE);
    }
    DWORD mode, written;
    if (GetConsoleMode(out, &mode))
        return WriteConsoleW(out, help, ARRAYSIZE(help) - 1, &written, nullptr) ? 0 : 1;
    if (GetFileType(out) != FILE_TYPE_UNKNOWN)
    {
        auto bytes = winrt::to_string(help);
        return WriteFile(out, bytes.data(), DWORD(bytes.size()), &written, nullptr) && written == bytes.size() ? 0 : 1;
    }
    return MessageBoxW(nullptr, help, L"BingWallLite", MB_OK | MB_ICONINFORMATION) ? 0 : 1;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    try
    {
        int n;
        auto args = CommandLineToArgvW(GetCommandLineW(), &n);
        wstring a = n > 1 ? args[1] : L"--start";
        LocalFree(args);
        if (a == L"--help" || a == L"-h" || a == L"/?")
            return showHelp();

        wchar_t buf[32768];
        require(GetModuleFileNameW(nullptr, buf, 32768) != 0, "path");
        exe = buf;
        require(GetEnvironmentVariableW(L"LOCALAPPDATA", buf, 32768) != 0, "profile");
        root = fs::path(buf) / L"BingWallLite";
        fs::create_directories(root);
        ini = root / L"config.ini";
        state = root / L"state.ini";
        config();
        if (a == L"--worker" || a == L"--worker-force" || a == L"--probe")
        {
            HANDLE lock = CreateMutexW(nullptr, FALSE, L"Local\\BingWallLite.Worker");
            if (!lock || GetLastError() == ERROR_ALREADY_EXISTS)
                return 1;
            return update(a == L"--worker-force", a == L"--probe");
        }
        if (a == L"--install")
        {
            if (!fs::exists(ini))
                ofstream(ini) << "[General]\nMarket=ru-RU\nResolution=UHD\nKeepImages=7\nRetryMinutes=30\n";
            autorun(true);
            CloseHandle(launch(L"--start").hProcess);
            return 0;
        }
        if (a == L"--start")
            return broker();
        if (a == L"--uninstall")
            autorun(false);
        int i = a == L"--update" ? 1 : a == L"--force" ? 2 : a == L"--reload" ? 3 : 0;
        if (!i && a != L"--stop" && a != L"--status" && a != L"--uninstall" && a != L"--restart")
            return 4;
        HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, names[i]);
        if (a == L"--status")
            return event ? 0 : 3;
        if (event)
        {
            SetEvent(event);
            CloseHandle(event);
        }
        if (a == L"--restart" || a == L"--uninstall")
        {
            for (int j = 0; j < 100; j++)
            {
                HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\BingWallLite.Broker");
                if (!h)
                {
                    if (a == L"--restart")
                        return broker();
                    restoreOriginal();
                    return 0;
                }
                CloseHandle(h);
                Sleep(50);
            }
            return 1;
        }
        return event ? 0 : 3;
    }
    catch (const winrt::hresult_error &e)
    {
        logError(winrt::to_string(e.message()).c_str());
    }
    catch (const exception &e)
    {
        logError(e.what());
    }
    return 1;
}
