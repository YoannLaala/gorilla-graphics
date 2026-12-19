#include "shader_cooker.hpp"

#include "process/process.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>

namespace Gorilla::Graphics
{
    bool cook_shader(const std::filesystem::path& source, std::vector<uint8_t>& bytes, std::string& error)
    {
        const auto name = source.filename().string();
        const char* profile = nullptr;
        if (name.ends_with("_vert.hlsl") || name.ends_with(".vert.hlsl"))
            profile = "vs_6_0";
        else if (name.ends_with("_frag.hlsl") || name.ends_with(".frag.hlsl"))
            profile = "ps_6_0";
        else
        {
            error = "Shader must end in _vert.hlsl or _frag.hlsl";
            return false;
        }

        const char* compiler = std::getenv("GORILLA_DXC");
        if (!compiler)
            compiler = GORILLA_DXC_PATH;

        const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto output = std::filesystem::temp_directory_path()
            / ("gorilla-shader-" + std::to_string(timestamp) + ".spv");
        Process process(compiler);
        const auto code = process.execute("-spirv", "-fspv-target-env=vulkan1.3", "-E", "main", "-T", profile,
            "-Fo", output.string().c_str(), source.string().c_str());

        bool success = false;
        if (code == 0)
        {
            std::ifstream stream(output, std::ios::binary | std::ios::ate);
            const auto size = stream.tellg();
            if (size >= 20 && size <= 32 * 1024 * 1024 && size % 4 == 0)
            {
                bytes.resize(static_cast<size_t>(size));
                stream.seekg(0);
                success = bool(stream.read(reinterpret_cast<char*>(bytes.data()), size));
            }
            if (!success)
                error = "Could not read DXC output for " + source.string();
        }
        else
            error = "DXC failed for " + source.string() + "\n" + process.get_stderr().get_buffer();

        std::error_code ignored;
        std::filesystem::remove(output, ignored);
        return success;
    }
}
