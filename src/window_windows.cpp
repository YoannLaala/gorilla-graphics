#include "window.hpp"

#include <windowsx.h>

#include <stdexcept>

namespace Gorilla::Graphics
{
    struct Window::State
    {
        HWND window = nullptr;
        HINSTANCE module = GetModuleHandleW(nullptr);
        uint32_t width = 0;
        uint32_t height = 0;
        int32_t cursor_x = 0;
        int32_t cursor_y = 0;
        bool dragging = false;
        bool zooming = false;
        bool open = true;
        WindowInput pending;

        ~State()
        {
            if (window)
                DestroyWindow(window);
        }

        static LRESULT CALLBACK handle(HWND handle, UINT message, WPARAM wparam, LPARAM lparam)
        {
            if (message == WM_NCCREATE)
            {
                const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
                SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
            }

            auto* state = reinterpret_cast<State*>(GetWindowLongPtrW(handle, GWLP_USERDATA));
            if (!state)
                return DefWindowProcW(handle, message, wparam, lparam);

            switch (message)
            {
            case WM_CLOSE:
                state->open = false;
                return 0;
            case WM_SIZE:
                state->width = LOWORD(lparam);
                state->height = HIWORD(lparam);
                return 0;
            case WM_KEYDOWN:
                if (wparam == VK_ESCAPE)
                    state->open = false;
                break;
            case WM_LBUTTONDOWN:
            case WM_RBUTTONDOWN:
                state->cursor_x = GET_X_LPARAM(lparam);
                state->cursor_y = GET_Y_LPARAM(lparam);
                if (GetKeyState(VK_MENU) < 0)
                {
                    state->dragging |= message == WM_LBUTTONDOWN;
                    state->zooming |= message == WM_RBUTTONDOWN;
                    SetCapture(handle);
                }
                return 0;
            case WM_LBUTTONUP:
                state->dragging = false;
                if (!state->zooming && GetCapture() == handle)
                    ReleaseCapture();
                return 0;
            case WM_RBUTTONUP:
                state->zooming = false;
                if (!state->dragging && GetCapture() == handle)
                    ReleaseCapture();
                return 0;
            case WM_CAPTURECHANGED:
                state->zooming = false;
                state->dragging = false;
                return 0;
            case WM_MOUSEMOVE:
            {
                const int32_t x = GET_X_LPARAM(lparam);
                const int32_t y = GET_Y_LPARAM(lparam);
                if (state->dragging)
                {
                    state->pending.drag_x += x - state->cursor_x;
                    state->pending.drag_y += y - state->cursor_y;
                }
                if (state->zooming)
                    state->pending.zoom += y - state->cursor_y;
                state->cursor_x = x;
                state->cursor_y = y;
                return 0;
            }
            case WM_MOUSEWHEEL:
                state->pending.zoom -= GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA;
                return 0;
            default:
                break;
            }
            return DefWindowProcW(handle, message, wparam, lparam);
        }
    };

    Window::Window(const char* title, uint32_t width, uint32_t height)
        : m_state(std::make_unique<State>())
    {
        auto& state = *m_state;
        constexpr wchar_t class_name[] = L"GorillaWindow";
        WNDCLASSEXW description{};
        description.cbSize = sizeof(description);
        description.lpfnWndProc = &State::handle;
        description.hInstance = state.module;
        description.hCursor = LoadCursor(nullptr, IDC_ARROW);
        description.lpszClassName = class_name;
        if (!RegisterClassExW(&description) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("Could not register the Win32 window class");

        wchar_t caption[128]{};
        if (!MultiByteToWideChar(CP_UTF8, 0, title, -1, caption, 128))
            throw std::runtime_error("Could not convert the Win32 window title");
        RECT bounds{0, 0, LONG(width), LONG(height)};
        AdjustWindowRect(&bounds, WS_OVERLAPPEDWINDOW, FALSE);
        state.width = width;
        state.height = height;
        state.window = CreateWindowExW(0, class_name, caption, WS_OVERLAPPEDWINDOW | WS_VISIBLE,
            CW_USEDEFAULT, CW_USEDEFAULT, bounds.right - bounds.left, bounds.bottom - bounds.top,
            nullptr, nullptr, state.module, &state);
        if (!state.window)
            throw std::runtime_error("Could not create a Win32 window");
    }

    Window::~Window() = default;
    const char* Window::surface_extension() { return VK_KHR_WIN32_SURFACE_EXTENSION_NAME; }

    VkSurfaceKHR Window::create_surface(VkInstance instance) const
    {
        VkWin32SurfaceCreateInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
        info.hinstance = m_state->module;
        info.hwnd = m_state->window;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        if (vkCreateWin32SurfaceKHR(instance, &info, nullptr, &surface) != VK_SUCCESS)
            throw std::runtime_error("Could not create the Vulkan Win32 surface");
        return surface;
    }

    bool Window::poll(WindowInput& input)
    {
        auto& state = *m_state;
        state.pending = {};
        MSG message;
        while (PeekMessageW(&message, state.window, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }

        input = state.pending;
        if (GetFocus() == state.window)
        {
            auto key = [](int32_t code) { return GetKeyState(code) < 0 ? 1 : 0; };
            input.forward = key('W') - key('S');
            input.right = key('D') - key('A');
            input.up = key('E') - key('Q');
        }
        return state.open;
    }

    uint32_t Window::width() const { return m_state->width; }
    uint32_t Window::height() const { return m_state->height; }
}
