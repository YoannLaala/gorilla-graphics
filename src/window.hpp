#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <memory>

namespace Gorilla::Graphics
{
    struct WindowInput
    {
        int32_t drag_x = 0;
        int32_t drag_y = 0;
        int32_t zoom = 0;
        int32_t forward = 0;
        int32_t right = 0;
        int32_t up = 0;
    };

    class Window
    {
    public:
        Window(const char* title, uint32_t width, uint32_t height);
        ~Window();
        Window(const Window&) = delete;
        Window& operator=(const Window&) = delete;

        static const char* surface_extension();
        VkSurfaceKHR create_surface(VkInstance instance) const;
        bool poll(WindowInput& input);
        uint32_t width() const;
        uint32_t height() const;

    private:
        struct State;
        std::unique_ptr<State> m_state;
    };
}
