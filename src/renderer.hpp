#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace Gorilla::Graphics
{
    class Window;

    struct Vertex
    {
        std::array<float, 3> position;
        std::array<float, 3> normal;
        std::array<float, 2> texcoord;
    };

    struct DrawInstance
    {
        std::array<float, 4> position_scale;
        std::array<float, 2> surface;
    };

    struct View
    {
        std::array<float, 16> clip_from_world;
        std::array<float, 4> eye;
        std::array<float, 4> point_light;
        std::array<float, 4> directional_light;
        std::array<float, 4> environment;
    };

    struct Image
    {
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<uint8_t> rgba;
    };

    class Renderer
    {
    public:
        explicit Renderer(Window* window = nullptr);
        ~Renderer();
        Renderer(const Renderer&) = delete;
        Renderer& operator=(const Renderer&) = delete;

        void set_environment(uint32_t size, std::span<const uint8_t> faces);
        void set_shaders(std::span<const uint32_t> vertex, std::span<const uint32_t> fragment);
        void set_geometry(std::span<const Vertex> vertices, std::span<const uint32_t> indices,
                          std::span<const DrawInstance> instances);
        bool draw(const View& view, uint32_t width, uint32_t height, Image* capture = nullptr);
        bool draw_image(const Image& image, uint32_t width, uint32_t height);

    private:
        struct State;
        std::unique_ptr<State> m_state;
    };
}
