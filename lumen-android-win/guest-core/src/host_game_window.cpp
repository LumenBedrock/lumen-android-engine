// game-window for liblumen-core.so: the one window lives in the host (api->window_*); its events come back
// through the LumenEventCallback and are re-emitted into GameWindow's callbacks, like a real backend does.
#include <lumen_guest.h>
#include <game_window_manager.h>
#include <log.h>
#include "settings.h"
#include <stdexcept>
#include <unistd.h>

namespace {

class HostGameWindow : public GameWindow {
public:
    HostGameWindow(const std::string& title, int width, int height, GraphicsApi api) : GameWindow(title, width, height, api) {
        if (!lumen_api->window_create(title.c_str(), width, height, &HostGameWindow::onHostEvent, this))
            throw std::runtime_error("the host could not create the game window");
    }

    void makeCurrent(bool current) override {
        lumen_api->window_make_current(current);
        if (current)
            onContextCurrent();
    }
    void setIcon(std::string const&) override {} // the host sets its own icon
    void show() override { lumen_api->window_show(); }
    void close() override { lumen_api->window_close(); }
    void pollEvents() override { testLook(); lumen_api->window_poll_events(); }
    void setCursorDisabled(bool disabled) override {
        Log::info("HostGameWindow", "cursor %s", disabled ? "captured (relative mouse)" : "released");
        lumen_api->window_set_cursor_disabled(disabled);
    }
    bool getCursorDisabled() override { return lumen_api->window_get_cursor_disabled(); }
    bool getFullscreen() override { return lumen_api->window_get_fullscreen(); }
    void setFullscreen(bool fullscreen) override { lumen_api->window_set_fullscreen(fullscreen); }
    void getWindowSize(int& width, int& height) const override { lumen_api->window_get_size(&width, &height); }
    void setClipboardText(std::string const& text) override { lumen_api->window_set_clipboard_text(text.c_str()); }
    void swapBuffers() override { lumen_api->window_swap_buffers(); }
    void setSwapInterval(int interval) override { lumen_api->window_set_swap_interval(interval); }
    void startTextInput() override { lumen_api->window_start_text_input(); }
    void stopTextInput() override { lumen_api->window_stop_text_input(); }
    int getKeyFromKeyCode(KeyCode code, int metaState) override { return lumen_api->window_get_key_from_keycode((int) code, metaState); }

private:
    // eglMakeCurrent calls ImGuiUIInit on Linux; its non-imgui part (vsync setting, GL strings in the log) happens here
    void onContextCurrent() {
        setSwapInterval(Settings::vsync ? 1 : 0);
        auto glGetString = (const char* (*)(unsigned)) lumen_api->gl_get_proc_address("glGetString");
        if (!glGetString)
            return;
        Log::info("GL", "Vendor: %s\n", glGetString(0x1F00));
        Log::info("GL", "Renderer: %s\n", glGetString(0x1F01));
        Log::info("GL", "Version: %s\n", glGetString(0x1F02));
    }

    // called by the host from window_poll_events, i.e. on the thread that polls: no exception may go back into host frames
    static void onHostEvent(void* user, const LumenEvent* e) {
        try {
            ((HostGameWindow*) user)->dispatch(*e);
        } catch (std::exception& ex) {
            Log::error("HostGameWindow", "event %d: %s", e->type, ex.what());
        } catch (...) {
            Log::error("HostGameWindow", "event %d: unknown exception", e->type);
        }
    }

    // test only (LUMEN_TEST_LOOK=1): a file "lumen-test-look" in the data folder feeds 20 relative mouse steps of +10 px
    // into the same path the host's relative mouse events take (Wine on Xvfb delivers no raw mouse motion)
    void testLook() {
        static bool on = getenv("LUMEN_TEST_LOOK");
        static int frame;
        if (!on || ++frame % 30 || access("/data/data/com.mojang.minecraftpe/lumen-test-look", F_OK))
            return;
        unlink("/data/data/com.mojang.minecraftpe/lumen-test-look");
        Log::info("HostGameWindow", "test look: 20 x +10 px relative");
        for (int i = 0; i < 20; i++)
            onMouseRelativePosition(10, 0);
    }

    void dispatch(const LumenEvent& e) {
        std::string text = e.text ? e.text : "";
        switch (e.type) {
            case LUMEN_EV_DRAW: onDraw(); break;
            case LUMEN_EV_WINDOW_SIZE: onWindowSizeChanged(e.i0, e.i1); break;
            case LUMEN_EV_MOUSE_BUTTON: onMouseButton(e.d0, e.d1, e.i0, e.i1 ? MouseButtonAction::RELEASE : MouseButtonAction::PRESS); break;
            case LUMEN_EV_MOUSE_POSITION: onMousePosition(e.d0, e.d1); break;
            case LUMEN_EV_MOUSE_RELATIVE: {
                static int logged;
                if (logged++ < 3) Log::info("HostGameWindow", "relative mouse %.1f %.1f", e.d0, e.d1);
                onMouseRelativePosition(e.d0, e.d1);
                break;
            }
            case LUMEN_EV_MOUSE_SCROLL: onMouseScroll(e.d0, e.d1, e.d2, e.d3); break;
            case LUMEN_EV_TOUCH_START: onTouchStart(e.i0, e.d0, e.d1); break;
            case LUMEN_EV_TOUCH_UPDATE: onTouchUpdate(e.i0, e.d0, e.d1); break;
            case LUMEN_EV_TOUCH_END: onTouchEnd(e.i0, e.d0, e.d1); break;
            case LUMEN_EV_KEYBOARD: onKeyboard((KeyCode) e.i0, e.i1 == 0 ? KeyAction::PRESS : e.i1 == 1 ? KeyAction::REPEAT : KeyAction::RELEASE, e.i2); break;
            case LUMEN_EV_KEYBOARD_TEXT: onKeyboardText(text); break;
            case LUMEN_EV_DROP: onDrop(text); break;
            case LUMEN_EV_PASTE: onPaste(text); break;
            case LUMEN_EV_GAMEPAD_STATE: onGamepadState(e.i0, e.i1 != 0); break;
            case LUMEN_EV_GAMEPAD_BUTTON: onGamepadButton(e.i0, (GamepadButtonId) e.i1, e.i2 != 0); break;
            case LUMEN_EV_GAMEPAD_AXIS: onGamepadAxis(e.i0, (GamepadAxisId) e.i1, e.f0); break;
            case LUMEN_EV_CLOSE: onClose(); break;
            default: Log::warn("HostGameWindow", "unknown host event %d", e.type);
        }
    }
};

class HostWindowManager : public GameWindowManager {
public:
    ProcAddrFunc getProcAddrFunc() override { return (ProcAddrFunc) lumen_api->gl_get_proc_address; }

    std::shared_ptr<GameWindow> createWindow(const std::string& title, int width, int height, GraphicsApi api) override {
        return std::make_shared<HostGameWindow>(title, width, height, api);
    }

    // the host's SDL3 brings its own gamepad database
    void addGamepadMappingFile(const std::string&) override {}
    void addGamePadMapping(const std::string&) override {}
};

}

std::shared_ptr<GameWindowManager> GameWindowManager::createManager() {
    return std::make_shared<HostWindowManager>();
}

bool GameWindowErrorHandler::onError(std::string title, std::string errormsg) {
    Log::error(title.c_str(), "%s", errormsg.c_str());
    return true;
}
