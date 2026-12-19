#include "window.hpp"

#include <stdexcept>

namespace Gorilla::Graphics
{
    struct Window::State {};
    Window::Window(const char*, uint32_t, uint32_t)
    {
        throw std::runtime_error("Native windowing is unavailable on this platform");
    }
    Window::~Window() = default;
    const char* Window::surface_extension() { return nullptr; }
    VkSurfaceKHR Window::create_surface(VkInstance) const { return VK_NULL_HANDLE; }
    bool Window::poll(WindowInput&) { return false; }
    uint32_t Window::width() const { return 0; }
    uint32_t Window::height() const { return 0; }
}
