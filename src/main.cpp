/**
 * \file main.cpp
 * \ingroup app
 * \brief Entry point: DPI awareness, single instance, message loop.
 */
#include "AppController.h"
#include "Log.h"
#include "Updater.h"

namespace {

// Enable per-monitor DPI awareness v2 dynamically (works without a manifest
// and stays quiet on older systems).
void EnableDpiAwareness() {
    using PFN_SetCtx = BOOL(WINAPI*)(HANDLE);
    if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
        auto setCtx = reinterpret_cast<PFN_SetCtx>(
            reinterpret_cast<void*>(
                ::GetProcAddress(user32, "SetProcessDpiAwarenessContext")));
        if (setCtx && setCtx(reinterpret_cast<HANDLE>(-4))) {  // PER_MONITOR_AWARE_V2
            return;
        }
    }
    ::SetProcessDPIAware();
}

}  // namespace

/**
 * \brief Application entry point.
 *
 * Enables DPI awareness, uses a named mutex to make sure only a single
 * instance runs, and hands off to \ref mfly::AppController.
 *
 * With \c --updated \<pid\> (see Updater.h) it first waits for the process it
 * replaces to end.
 *
 * \param instance Module instance.
 * \return Process exit code.
 */
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    mfly::log::NameCurrentThread(L"UI");
    EnableDpiAwareness();
    // Started by an update: wait until the old process has ended and released the mutex.
    mfly::updater::HandleStartup();

    HANDLE single = ::CreateMutexW(nullptr, TRUE, L"Local\\MinFlyout.SingleInstance");
    if (!single || ::GetLastError() == ERROR_ALREADY_EXISTS) {
        WRITE_WARNING_LOG(L"Second instance rejected");
        ::MessageBoxW(nullptr, L"MinFlyout is already running.", L"MinFlyout",
                      MB_ICONINFORMATION | MB_OK);
        return 0;
    }

    mfly::AppController& app = mfly::AppController::Instance();
    if (!app.Init(instance)) {
        WRITE_ERROR_LOG(L"Initialization failed, exiting");
        app.Shutdown();
        mfly::log::Shutdown();
        ::MessageBoxW(nullptr,
                      L"Initialization failed (could not install the mouse hook).",
                      L"MinFlyout", MB_ICONERROR | MB_OK);
        return 1;
    }

    const int result = app.RunMessageLoop();
    app.Shutdown();
    WRITE_INFO_LOG(mfly::log::dformat(L"Exit code {}", result));
    mfly::log::Shutdown();  // the file is written by a background thread: flush it
    ::ReleaseMutex(single);
    ::CloseHandle(single);
    return result;
}
