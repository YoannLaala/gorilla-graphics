#include "window.hpp"

#include <X11/keysym.h>
#include <xcb/xcb.h>

#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace Gorilla::Graphics
{
    struct Window::State
    {
        xcb_connection_t* connection = nullptr;
        xcb_window_t window = XCB_NONE;
        xcb_atom_t protocols = XCB_NONE;
        xcb_atom_t close = XCB_NONE;
        uint32_t width = 0;
        uint32_t height = 0;
        int16_t cursor_x = 0;
        int16_t cursor_y = 0;
        bool dragging = false;
        bool zooming = false;
        bool open = true;
        std::array<bool, 6> keys{};
        std::array<xcb_keysym_t, 256> key_symbols{};

        ~State()
        {
            if (connection)
                xcb_disconnect(connection);
        }
    };

    namespace
    {
        xcb_atom_t atom(xcb_connection_t* connection, const char* name)
        {
            const auto cookie = xcb_intern_atom(connection, 0, std::strlen(name), name);
            std::unique_ptr<xcb_intern_atom_reply_t, decltype(&std::free)> reply(
                xcb_intern_atom_reply(connection, cookie, nullptr), &std::free);
            return reply ? reply->atom : XCB_NONE;
        }

        constexpr std::array<xcb_keysym_t, 6> movement_keys{XK_w, XK_s, XK_d, XK_a, XK_e, XK_q};
    }

    Window::Window(const char* title, uint32_t width, uint32_t height)
        : m_state(std::make_unique<State>())
    {
        auto& state = *m_state;
        int32_t screen_index = 0;
        state.connection = xcb_connect(nullptr, &screen_index);
        if (xcb_connection_has_error(state.connection))
            throw std::runtime_error("Could not connect to the X11 display");

        const auto* setup = xcb_get_setup(state.connection);
        auto screens = xcb_setup_roots_iterator(setup);
        for (int32_t i = 0; i < screen_index && screens.rem; ++i)
            xcb_screen_next(&screens);
        if (!screens.rem)
            throw std::runtime_error("X11 screen is unavailable");

        state.width = width;
        state.height = height;
        state.window = xcb_generate_id(state.connection);
        const auto* screen = screens.data;
        const uint32_t values[] = {
            screen->black_pixel,
            XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_POINTER_MOTION
                | XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE
                | XCB_EVENT_MASK_KEY_PRESS | XCB_EVENT_MASK_KEY_RELEASE | XCB_EVENT_MASK_FOCUS_CHANGE
        };
        const auto create = xcb_create_window_checked(state.connection, XCB_COPY_FROM_PARENT, state.window,
            screen->root, 0, 0, width, height, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual,
            XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, values);
        std::unique_ptr<xcb_generic_error_t, decltype(&std::free)> error(xcb_request_check(state.connection, create), &std::free);
        if (error)
            throw std::runtime_error("Could not create the X11 window");

        state.protocols = atom(state.connection, "WM_PROTOCOLS");
        state.close = atom(state.connection, "WM_DELETE_WINDOW");
        xcb_change_property(state.connection, XCB_PROP_MODE_REPLACE, state.window,
            state.protocols, XCB_ATOM_ATOM, 32, 1, &state.close);
        xcb_change_property(state.connection, XCB_PROP_MODE_REPLACE, state.window,
            XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8, std::strlen(title), title);

        const auto key_cookie = xcb_get_keyboard_mapping(state.connection, setup->min_keycode,
            setup->max_keycode - setup->min_keycode + 1);
        std::unique_ptr<xcb_get_keyboard_mapping_reply_t, decltype(&std::free)> key_map(
            xcb_get_keyboard_mapping_reply(state.connection, key_cookie, nullptr), &std::free);
        if (key_map && key_map->keysyms_per_keycode)
        {
            const auto* symbols = xcb_get_keyboard_mapping_keysyms(key_map.get());
            for (uint32_t key = setup->min_keycode; key <= setup->max_keycode; ++key)
                state.key_symbols[key] = symbols[(key - setup->min_keycode) * key_map->keysyms_per_keycode];
        }

        xcb_map_window(state.connection, state.window);
        xcb_flush(state.connection);
    }

    Window::~Window() = default;

    const char* Window::surface_extension()
    {
        return VK_KHR_XCB_SURFACE_EXTENSION_NAME;
    }

    VkSurfaceKHR Window::create_surface(VkInstance instance) const
    {
        VkXcbSurfaceCreateInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR;
        info.connection = m_state->connection;
        info.window = m_state->window;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        if (vkCreateXcbSurfaceKHR(instance, &info, nullptr, &surface) != VK_SUCCESS)
            throw std::runtime_error("Could not create the Vulkan XCB surface");
        return surface;
    }

    bool Window::poll(WindowInput& input)
    {
        auto& state = *m_state;
        input = {};
        while (auto* event = xcb_poll_for_event(state.connection))
        {
            std::unique_ptr<xcb_generic_event_t, decltype(&std::free)> owner(event, &std::free);
            switch (event->response_type & 0x7f)
            {
            case XCB_CLIENT_MESSAGE:
            {
                const auto& message = *reinterpret_cast<xcb_client_message_event_t*>(event);
                if (message.type == state.protocols && message.data.data32[0] == state.close)
                    state.open = false;
                break;
            }
            case XCB_DESTROY_NOTIFY:
                state.open = false;
                break;
            case XCB_CONFIGURE_NOTIFY:
            {
                const auto& configuration = *reinterpret_cast<xcb_configure_notify_event_t*>(event);
                state.width = configuration.width;
                state.height = configuration.height;
                break;
            }
            case XCB_FOCUS_OUT:
                state.keys = {};
                state.dragging = false;
                state.zooming = false;
                break;
            case XCB_BUTTON_PRESS:
            {
                const auto& button = *reinterpret_cast<xcb_button_press_event_t*>(event);
                const bool alt = (button.state & XCB_MOD_MASK_1) != 0;
                state.cursor_x = button.event_x;
                state.cursor_y = button.event_y;
                if (button.detail == 1)
                    state.dragging = alt;
                if (button.detail == 3)
                    state.zooming = alt;
                if (button.detail == 4)
                    --input.zoom;
                if (button.detail == 5)
                    ++input.zoom;
                break;
            }
            case XCB_BUTTON_RELEASE:
            {
                const auto& button = *reinterpret_cast<xcb_button_release_event_t*>(event);
                if (button.detail == 1)
                    state.dragging = false;
                if (button.detail == 3)
                    state.zooming = false;
                break;
            }
            case XCB_MOTION_NOTIFY:
            {
                const auto& motion = *reinterpret_cast<xcb_motion_notify_event_t*>(event);
                if (state.dragging)
                {
                    input.drag_x += motion.event_x - state.cursor_x;
                    input.drag_y += motion.event_y - state.cursor_y;
                }
                if (state.zooming)
                    input.zoom += motion.event_y - state.cursor_y;
                state.cursor_x = motion.event_x;
                state.cursor_y = motion.event_y;
                break;
            }
            case XCB_KEY_PRESS:
            case XCB_KEY_RELEASE:
            {
                const auto& key = *reinterpret_cast<xcb_key_press_event_t*>(event);
                const bool pressed = (event->response_type & 0x7f) == XCB_KEY_PRESS;
                const auto symbol = state.key_symbols[key.detail];
                if (pressed && symbol == XK_Escape)
                    state.open = false;
                for (size_t i = 0; i < movement_keys.size(); ++i)
                {
                    if (symbol == movement_keys[i])
                        state.keys[i] = pressed;
                }
                break;
            }
            default:
                break;
            }
        }
        input.forward = int32_t(state.keys[0]) - int32_t(state.keys[1]);
        input.right = int32_t(state.keys[2]) - int32_t(state.keys[3]);
        input.up = int32_t(state.keys[4]) - int32_t(state.keys[5]);
        return state.open && !xcb_connection_has_error(state.connection);
    }

    uint32_t Window::width() const { return m_state->width; }
    uint32_t Window::height() const { return m_state->height; }
}
