#include "editor/app/game_preview.h"

#include "core/encoding/yaml_contract.h"
#include "core/io/file_io.h"
#include "core/io/filesystem_path.h"
#include "core/text/number_format.h"
#include "editor/workspace/editor_shell.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <string_view>
#include <thread>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif !defined(__EMSCRIPTEN__)
#include <cerrno>
#include <csignal>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif
namespace arp::editor {
#if defined(_WIN32)
struct ProcessWindowSearch {
    DWORD processId = 0;
    HWND window = nullptr;
};

BOOL CALLBACK findProcessWindow(HWND window, LPARAM parameter)
{
    auto& search = *reinterpret_cast<ProcessWindowSearch*>(parameter);
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (processId != search.processId || !IsWindowVisible(window) || GetWindow(window, GW_OWNER))
        return TRUE;
    wchar_t className[64]{};
    GetClassNameW(window, className, 64);
    if (std::wcscmp(className, L"ConsoleWindowClass") == 0)
        return TRUE;
    search.window = window;
    return FALSE;
}

HWND findProcessWindow(DWORD processId)
{
    ProcessWindowSearch search{processId, nullptr};
    EnumWindows(findProcessWindow, reinterpret_cast<LPARAM>(&search));
    return search.window;
}

struct GamePreviewHost::Impl final {
public:
    ~Impl() { close(); }

    bool startPlayer(const std::filesystem::path& root,
        const std::filesystem::path& executable,
        const std::filesystem::path& boot,
        arp::core::pmr::String& error)
    {
        if (process_)
            return false;
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        ready_ = CreateEventW(&inherit, TRUE, FALSE, nullptr);
        stop_ = CreateEventW(&inherit, TRUE, FALSE, nullptr);
        HANDLE writer = nullptr;
        if (!ready_ || !stop_ || !CreatePipe(&playerErrors_, &writer, &inherit, errorLimit)) {
            error = "EDITOR-PLAYER-SESSION-CREATE";
            releaseHandles();
            return false;
        }
        const HANDLE nullDevice = CreateFileW(L"NUL",
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            &inherit,
            OPEN_EXISTING,
            0,
            nullptr);
        HANDLE inherited[]{ready_, stop_, writer, nullDevice};
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        arp::core::pmr::Vector<std::uint8_t> memory(size);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = startup.StartupInfo.hStdOutput = nullDevice;
        startup.StartupInfo.hStdError = writer;
        startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory.data());
        if (nullDevice == INVALID_HANDLE_VALUE || !size
            || !InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size)) {
            if (nullDevice != INVALID_HANDLE_VALUE)
                CloseHandle(nullDevice);
            CloseHandle(writer);
            error = "EDITOR-PLAYER-SESSION-CREATE";
            releaseHandles();
            return false;
        }
        arp::core::pmr::Vector<wchar_t> command;
        const auto append = [&](std::wstring_view value) {
            command.insert(command.end(), value.begin(), value.end());
        };
        append(L"\"");
        append(executable.native());
        append(L"\" --run-window \"");
        append(boot.native());
        wchar_t handles[128]{};
        std::swprintf(handles,
            sizeof(handles) / sizeof(handles[0]),
            L"\" --session-v1 %llu %llu",
            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(ready_)),
            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(stop_)));
        append(handles);
        command.push_back(L'\0');
        PROCESS_INFORMATION info{};
        const bool started = UpdateProcThreadAttribute(startup.lpAttributeList,
                                 0,
                                 PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                 inherited,
                                 sizeof(inherited),
                                 nullptr,
                                 nullptr)
            && CreateProcessW(executable.c_str(),
                command.data(),
                nullptr,
                nullptr,
                TRUE,
                EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
                nullptr,
                root.c_str(),
                &startup.StartupInfo,
                &info);
        DeleteProcThreadAttributeList(startup.lpAttributeList);
        CloseHandle(writer);
        CloseHandle(nullDevice);
        if (!started) {
            error = "EDITOR-PLAYER-SESSION-LAUNCH";
            releaseHandles();
            return false;
        }
        CloseHandle(info.hThread);
        startedAt_ = std::chrono::steady_clock::now();
        process_ = info.hProcess;
        processId_ = info.dwProcessId;
        playerExit_ = false;
        playerDiagnostic_.clear();
        errorTail_.clear();
        return true;
    }

    bool start(const std::filesystem::path& projectRoot,
        const std::filesystem::path& executable,
        arp::core::pmr::String& error)
    {
        if (process_) {
            error = "A game process is already active.";
            return false;
        }
        arp::core::pmr::Vector<wchar_t> command{&arp::core::defaultCpuMemoryResource()};
        command.push_back(L'"');
        command.insert(command.end(), executable.native().begin(), executable.native().end());
        constexpr std::wstring_view resourceRootOption = L"\" --resource-root \"";
        command.insert(command.end(), resourceRootOption.begin(), resourceRootOption.end());
        command.insert(command.end(), projectRoot.native().begin(), projectRoot.native().end());
        constexpr std::wstring_view previewOptions =
            L"\" --rhi-backend vulkan --width 1280 --height 720";
        command.insert(command.end(), previewOptions.begin(), previewOptions.end());
        command.push_back(L'\0');
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION processInfo{};
        if (!CreateProcessW(executable.c_str(),
                command.data(),
                nullptr,
                nullptr,
                FALSE,
                0,
                nullptr,
                projectRoot.c_str(),
                &startup,
                &processInfo)) {
            error = "CreateProcessW failed with Win32 error ";
            arp::core::appendUnsigned(error, GetLastError());
            error += '.';
            return false;
        }
        CloseHandle(processInfo.hThread);
        process_ = processInfo.hProcess;
        processId_ = processInfo.dwProcessId;
        return true;
    }

    bool requestStop()
    {
        if (!process_)
            return false;
        stopping_ = true;
        stopRequestedAt_ = std::chrono::steady_clock::now();
        if (stop_)
            return SetEvent(stop_) != FALSE;
        if (window_ && IsWindow(window_))
            PostMessageW(window_, WM_CLOSE, 0, 0);
        return true;
    }

    bool hasEditorWindow() const { return editorWindow_ != nullptr; }

    bool hasProcess() const { return process_ != nullptr; }

    bool playerSession() const { return ready_ != nullptr; }

    bool playerExit() const { return playerExit_; }

    const auto& playerDiagnostic() const { return playerDiagnostic_; }

    Update update(const arp::ui::LayoutRect* viewport,
        unsigned pixelWidth,
        unsigned pixelHeight,
        bool visible)
    {
        const auto editorWindow = editorWindow_;
        if (!process_)
            return Update::Idle;
        if (ready_)
            return updatePlayer();
        // The exit code can become visible before Windows has finished process
        // teardown. Only the signalled process handle proves normal exit.
        if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
            releaseHandles();
            return Update::Exited;
        }
        if (stopping_) {
            if (std::chrono::steady_clock::now() - stopRequestedAt_ > std::chrono::seconds(12)) {
                TerminateProcess(process_, 1);
                WaitForSingleObject(process_, 3000);
                releaseHandles();
                return Update::Exited;
            }
            return Update::Starting;
        }
        if (!window_) {
            window_ = findProcessWindow(processId_);
            if (!window_)
                return Update::Starting;
            SetLastError(ERROR_SUCCESS);
            if (!SetParent(window_, editorWindow) && GetLastError() != ERROR_SUCCESS) {
                requestStop();
                return Update::Starting;
            }
            editorThreadId_ = GetWindowThreadProcessId(editorWindow, nullptr);
            gameThreadId_ = GetWindowThreadProcessId(window_, nullptr);
            if (editorThreadId_ != 0 && gameThreadId_ != 0 && editorThreadId_ != gameThreadId_)
                inputAttached_ = AttachThreadInput(editorThreadId_, gameThreadId_, TRUE) != FALSE;
            const auto parentStyle = GetWindowLongPtrW(editorWindow, GWL_STYLE);
            if ((parentStyle & static_cast<LONG_PTR>(WS_CLIPCHILDREN)) == 0) {
                SetWindowLongPtrW(
                    editorWindow, GWL_STYLE, parentStyle | static_cast<LONG_PTR>(WS_CLIPCHILDREN));
                SetWindowPos(editorWindow,
                    nullptr,
                    0,
                    0,
                    0,
                    0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            }
            auto style = GetWindowLongPtrW(window_, GWL_STYLE);
            style &= ~static_cast<LONG_PTR>(WS_POPUP | WS_CAPTION | WS_THICKFRAME | WS_SYSMENU
                | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
            style &= ~static_cast<LONG_PTR>(WS_VISIBLE);
            style |= static_cast<LONG_PTR>(WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
            SetWindowLongPtrW(window_, GWL_STYLE, style);
            SetWindowPos(window_,
                HWND_TOP,
                0,
                0,
                0,
                0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            geometryValid_ = false;
            windowVisible_ = false;
        }
        if (!editorWindow || !viewport || pixelWidth == 0 || pixelHeight == 0)
            return Update::Running;
        if (!visible) {
            if (windowVisible_)
                ShowWindow(window_, SW_HIDE);
            windowVisible_ = false;
            return Update::Running;
        }
        const int x = static_cast<int>(std::lround(viewport->x * pixelWidth / 1920.0f));
        const int y = static_cast<int>(std::lround(viewport->y * pixelHeight / 1080.0f));
        const int width =
            std::max(1, static_cast<int>(std::lround(viewport->width * pixelWidth / 1920.0f)));
        const int height =
            std::max(1, static_cast<int>(std::lround(viewport->height * pixelHeight / 1080.0f)));
        const bool geometryChanged =
            !geometryValid_ || x != x_ || y != y_ || width != width_ || height != height_;
        if (geometryChanged || !windowVisible_) {
            UINT flags = SWP_NOACTIVATE;
            if (!geometryChanged)
                flags |= SWP_NOMOVE | SWP_NOSIZE;
            if (!windowVisible_)
                flags |= SWP_SHOWWINDOW;
            SetWindowPos(window_, nullptr, x, y, width, height, flags);
            x_ = x;
            y_ = y;
            width_ = width;
            height_ = height;
            geometryValid_ = true;
            windowVisible_ = true;
        }
        return Update::Running;
    }

private:
    // Read only available bytes, including after exit. Keep child output separate
    // from the Editor's state lines and bound both storage and work per update.
    static constexpr DWORD errorLimit = 4096;

    void collectPlayerErrors()
    {
        DWORD available = 0;
        if (!PeekNamedPipe(playerErrors_, nullptr, 0, nullptr, &available, nullptr))
            return;
        char buffer[errorLimit];
        DWORD count = 0;
        if (!available
            || !ReadFile(playerErrors_, buffer, std::min(available, errorLimit), &count, nullptr))
            return;
        for (DWORD i = 0; i < count; ++i) {
            if (static_cast<unsigned char>(buffer[i]) < ' ')
                buffer[i] = ' ';
        }
        if (errorTail_.size() + count > errorLimit)
            errorTail_.erase(0, errorTail_.size() + count - errorLimit);
        errorTail_.append(buffer, count);
    }

    Update updatePlayer()
    {
        const auto now = std::chrono::steady_clock::now();
        const bool exited = WaitForSingleObject(process_, 0) == WAIT_OBJECT_0;
        collectPlayerErrors();
        if (exited) {
            DWORD code = 1;
            GetExitCodeProcess(process_, &code);
            if ((code || !playerDiagnostic_.empty()) && !errorTail_.empty()) {
                std::fprintf(stderr, "PLAYER-STDERR: %s\n", errorTail_.c_str());
                std::fflush(stderr);
            }
            if (playerDiagnostic_.empty()) {
                playerDiagnostic_ = code == 0 ? "EDITOR-PLAYER-EXITED" : "EDITOR-PLAYER-EXIT-ERROR";
                playerDiagnostic_ += " ";
                core::appendUnsigned(playerDiagnostic_, code);
            }
            playerExit_ = true;
            releaseHandles();
            return Update::Exited;
        }
        if (stopping_) {
            if (now - stopRequestedAt_ > std::chrono::seconds(12)) {
                if (playerDiagnostic_.empty())
                    playerDiagnostic_ = "EDITOR-PLAYER-STOP-TIMEOUT";
                TerminateProcess(process_, 1);
            }
            return Update::Starting;
        }
        if (WaitForSingleObject(ready_, 0) == WAIT_OBJECT_0)
            return Update::Running;
        if (now - startedAt_ > std::chrono::seconds(30)) {
            playerDiagnostic_ = "EDITOR-PLAYER-READY-TIMEOUT";
            requestStop();
        }
        return Update::Starting;
    }

    void close()
    {
        if (process_) {
            if (stop_)
                SetEvent(stop_);
            else if (window_ && IsWindow(window_))
                PostMessageW(window_, WM_CLOSE, 0, 0);
            if (WaitForSingleObject(process_, 5000) == WAIT_TIMEOUT)
                TerminateProcess(process_, 1);
            releaseHandles();
        }
    }

    void releaseHandles()
    {
        if (inputAttached_)
            AttachThreadInput(editorThreadId_, gameThreadId_, FALSE);
        if (process_)
            CloseHandle(process_);
        if (ready_)
            CloseHandle(ready_);
        if (stop_)
            CloseHandle(stop_);
        if (playerErrors_)
            CloseHandle(playerErrors_);
        playerErrors_ = nullptr;
        ready_ = stop_ = nullptr;
        process_ = nullptr;
        processId_ = 0;
        window_ = nullptr;
        stopping_ = false;
        editorThreadId_ = 0;
        gameThreadId_ = 0;
        inputAttached_ = false;
        geometryValid_ = false;
        windowVisible_ = false;
    }

    HWND editorWindow_ = findProcessWindow(GetCurrentProcessId());
    HANDLE process_ = nullptr;
    HANDLE ready_ = nullptr, stop_ = nullptr;
    HANDLE playerErrors_ = nullptr;
    core::pmr::String errorTail_;
    std::chrono::steady_clock::time_point startedAt_{};
    core::pmr::String playerDiagnostic_;
    bool playerExit_ = false;
    DWORD processId_ = 0;
    DWORD editorThreadId_ = 0, gameThreadId_ = 0;
    HWND window_ = nullptr;
    bool stopping_ = false;
    bool inputAttached_ = false;
    bool geometryValid_ = false;
    bool windowVisible_ = false;
    int x_ = 0, y_ = 0, width_ = 0, height_ = 0;
    std::chrono::steady_clock::time_point stopRequestedAt_{};
};
#elif !defined(__EMSCRIPTEN__)
// On platforms without a portable native child-window API, run the game as a
// normal top-level window. Keyboard and pointer input then follow the OS path.
struct GamePreviewHost::Impl final {
public:
    ~Impl() { close(); }

    bool start(const std::filesystem::path& projectRoot,
        const std::filesystem::path& executable,
        arp::core::pmr::String& error)
    {
        if (process_ > 0) {
            error = "A game process is already active.";
            return false;
        }
        auto executableString = arp::core::toPmrString(executable.string());
        auto rootString = arp::core::toPmrString(projectRoot.string());
#if defined(__APPLE__)
        char* backend = const_cast<char*>("--rhi-backend");
        char* backendName = const_cast<char*>("metal");
#else
        char* backend = const_cast<char*>("--rhi-backend");
        char* backendName = const_cast<char*>("vulkan");
#endif
        char* argv[] = {executableString.data(),
            const_cast<char*>("--resource-root"),
            rootString.data(),
            backend,
            backendName,
            const_cast<char*>("--width"),
            const_cast<char*>("1280"),
            const_cast<char*>("--height"),
            const_cast<char*>("720"),
            nullptr};
        const int result =
            posix_spawn(&process_, executableString.c_str(), nullptr, nullptr, argv, environ);
        if (result != 0) {
            process_ = -1;
            error = "posix_spawn failed with error ";
            arp::core::appendUnsigned(error, static_cast<unsigned>(result));
            error += '.';
            return false;
        }
        stopping_ = false;
        return true;
    }

    bool requestStop()
    {
        if (process_ <= 0)
            return false;
        stopping_ = true;
        stopRequestedAt_ = std::chrono::steady_clock::now();
        kill(process_, SIGTERM);
        return true;
    }

    bool hasEditorWindow() const { return true; }

    bool hasProcess() const { return process_ > 0; }

    Update update(const arp::ui::LayoutRect*, unsigned, unsigned, bool)
    {
        if (process_ <= 0)
            return Update::Idle;
        int status = 0;
        const pid_t result = waitpid(process_, &status, WNOHANG);
        if (result == process_ || (result < 0 && errno == ECHILD)) {
            process_ = -1;
            stopping_ = false;
            return Update::Exited;
        }
        if (result < 0) {
            process_ = -1;
            stopping_ = false;
            return Update::Exited;
        }
        if (stopping_
            && std::chrono::steady_clock::now() - stopRequestedAt_ > std::chrono::seconds(12))
            kill(process_, SIGKILL);
        return Update::Running;
    }

private:
    void close()
    {
        if (process_ <= 0)
            return;
        kill(process_, SIGTERM);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline) {
            const auto result = waitpid(process_, nullptr, WNOHANG);
            if (result == process_ || (result < 0 && errno == ECHILD)) {
                process_ = -1;
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        kill(process_, SIGKILL);
        while (waitpid(process_, nullptr, 0) < 0 && errno == EINTR) {
        }
        process_ = -1;
    }

    pid_t process_ = -1;
    bool stopping_ = false;
    std::chrono::steady_clock::time_point stopRequestedAt_{};
};
#else
struct GamePreviewHost::Impl final {
public:
    bool start(
        const std::filesystem::path&, const std::filesystem::path&, arp::core::pmr::String& error)
    {
        error = "Launching a native game process is unavailable in the browser build.";
        return false;
    }

    bool requestStop() { return false; }

    bool hasEditorWindow() const { return true; }

    bool hasProcess() const { return false; }

    Update update(const arp::ui::LayoutRect*, unsigned, unsigned, bool) { return Update::Idle; }
};
#endif

GamePreviewHost::GamePreviewHost(std::filesystem::path legacyWoccExecutable)
    : impl_(core::makeUnique<Impl>()), legacyWoccExecutable_(std::move(legacyWoccExecutable))
{}

GamePreviewHost::~GamePreviewHost() = default;

bool GamePreviewHost::hasEditorWindow() const
{
    return impl_->hasEditorWindow();
}

bool GamePreviewHost::start(const std::filesystem::path& root, core::pmr::String& diagnostic)
{
    if (legacyWoccExecutable_.empty()) {
        diagnostic = "EDITOR-PLAYER-NOT-IMPLEMENTED: project Player is not available yet.";
        return false;
    }
    std::error_code error;
    if (!legacyWoccExecutable_.is_absolute()
        || !std::filesystem::is_regular_file(legacyWoccExecutable_, error) || error) {
        diagnostic =
            "EDITOR-LEGACY-PREVIEW-EXECUTABLE: supply an existing absolute executable path.";
        return false;
    }
    if (!root.is_absolute() || !std::filesystem::is_directory(root, error) || error) {
        diagnostic = "EDITOR-LEGACY-PREVIEW-ROOT: supply an existing absolute resource root.";
        return false;
    }
    // Canonical paths keep a trailing directory separator from escaping the
    // closing Windows command-line quote. No executable candidates are probed.
    const auto executable = std::filesystem::canonical(legacyWoccExecutable_, error);
    if (error) {
        diagnostic = "EDITOR-LEGACY-PREVIEW-EXECUTABLE: cannot resolve the explicit executable.";
        return false;
    }
    const auto resourceRoot = std::filesystem::canonical(root, error);
    if (error) {
        diagnostic = "EDITOR-LEGACY-PREVIEW-ROOT: cannot resolve the explicit resource root.";
        return false;
    }
    diagnostic.clear();
    return impl_->start(resourceRoot, executable, diagnostic);
}

bool GamePreviewHost::requestStop()
{
    return impl_->requestStop();
}

GamePreviewHost::Update GamePreviewHost::update(
    const ui::LayoutRect* viewport, unsigned width, unsigned height, bool visible)
{
    return impl_->update(viewport, width, height, visible);
}

bool GamePreviewHost::synchronize(
    EditorShell& shell, unsigned width, unsigned height, bool minimized)
{
    bool dirty = false;
    const auto command = shell.consumeGamePreviewCommand();
    if (command == GamePreviewModel::Request::Start) {
        core::pmr::String diagnostic{&core::defaultCpuMemoryResource()};
#if defined(_WIN32)
        const auto* playerExecutable = std::getenv("ARP_PLAYER_EXECUTABLE");
        const auto* playerBoot = std::getenv("ARP_PLAYER_BOOT");
        if (playerExecutable || playerBoot) {
            bool started = false;
            try {
                using Y = core::YamlContract;
                if (legacyWoccExecutable_.empty() && playerExecutable && playerBoot
                    && shell.projectManifest() && !shell.sceneDirty()
                    && std::filesystem::u8path(playerExecutable).is_absolute()
                    && std::filesystem::u8path(playerBoot).is_absolute()) {
                    const auto executable =
                        std::filesystem::canonical(std::filesystem::u8path(playerExecutable));
                    const auto boot =
                        std::filesystem::canonical(std::filesystem::u8path(playerBoot));
                    const auto root = std::filesystem::canonical(shell.projectRoot());
                    if (core::FilePath::contains(root, boot)
                        && std::filesystem::is_regular_file(executable)
                        && std::filesystem::is_regular_file(boot)) {
                        const auto source = core::readTextFile(boot, 64 * 1024);
                        if (source.success) {
                            const auto data = Y::parseSingleDocument(source.text);
                            if (Y::text(data, "type") == "arp.player-boot"
                                && Y::uint32(data, "contractVersion") == 1
                                && Y::text(data, "presentation") == "Window2D"
                                && Y::text(data, "applicationId") == shell.projectManifest()->id)
                                started = impl_->startPlayer(root, executable, boot, diagnostic);
                        }
                    }
                }
            } catch (...) {
                diagnostic = "EDITOR-PLAYER-BOOT-READ";
            }
            if (!started && diagnostic.empty())
                diagnostic = "EDITOR-PLAYER-PUBLISHED-SCENE-REQUIRED";
            shell.setGamePreviewState(
                false, started, started ? "EDITOR-PLAYER-STARTING" : diagnostic.c_str());
            if (!started) {
                std::fprintf(stderr, "%s\n", diagnostic.c_str());
                std::fflush(stderr);
            }
        } else
#endif
            if (!legacyWoccExecutable_.empty() && shell.projectManifest()) {
            shell.setGamePreviewState(false,
                false,
                "EDITOR-LEGACY-PREVIEW-PROJECT-CONFLICT: Legacy WOCC cannot run an Editor project.");
        } else if (start(shell.projectRoot(), diagnostic)) {
#if defined(_WIN32)
            shell.setGamePreviewState(
                false, true, "Legacy WOCC: waiting for the external game window...");
#else
            shell.setGamePreviewState(
                false, true, "Legacy WOCC: launched in a separate native window.");
#endif
        } else
            shell.setGamePreviewState(false, false, diagnostic.c_str());
        dirty = true;
    } else if (command == GamePreviewModel::Request::Stop && !requestStop()) {
        shell.setGamePreviewState(false, false, "Legacy WOCC preview stopped.");
        dirty = true;
    }
    // An idle host has no window geometry to update. Avoid resolving the full
    // workspace layout on every iteration of the event-driven idle loop.
    if (!impl_->hasProcess())
        return dirty;
    const auto layout = shell.runtime().canvas().resolveLayout();
    const auto* viewport = layout.findWidget(shell.id("viewport"));
    auto rect = viewport ? viewport->rect : ui::LayoutRect{};
    if (shell.outputOpen()) {
        if (const auto* output = layout.findWidget(shell.id("output_panel")))
            rect.height = std::max(1.0f, output->rect.y - rect.y);
    }
    const auto state = update(
        viewport ? &rect : nullptr, width, height, shell.workspace() == "Game" && !minimized);
#if defined(_WIN32)
    if (state == Update::Running && !shell.gamePreviewRunning()) {
        if (impl_->playerSession()) {
            shell.setGamePreviewState(true, false, "EDITOR-PLAYER-READY");
            std::fputs("EDITOR-PLAYER-READY\n", stdout);
            std::fflush(stdout);
        } else {
            shell.setGamePreviewState(
                true, false, "Legacy WOCC: external game window embedded; no Player handshake.");
        }
        dirty = true;
    }
#endif
    if (state == Update::Exited) {
#if defined(_WIN32)
        if (impl_->playerExit()) {
            shell.setGamePreviewState(false, false, impl_->playerDiagnostic().c_str());
            std::printf("%s\n", impl_->playerDiagnostic().c_str());
            std::fflush(stdout);
            return true;
        }
#endif
        shell.setGamePreviewState(
            false, false, "Legacy WOCC process exited; no Player shutdown handshake.");
        dirty = true;
    }
    return dirty;
}
} // namespace arp::editor
